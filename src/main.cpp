#include <Arduino.h>
#include <WiFi.h>
#include "config/Board.h"
#include "config/Settings.h"
#include "msp/MspClient.h"
#include "msp/MspBridge.h"
#include "camera/BlackmagicCamera.h"
#include "camera/GoProCamera.h"
#include "camera/DjiActionCamera.h"
#include "camera/DjiAction2Camera.h"
#include "web/WebUi.h"
#ifdef FCC_FC_FLASHER
#include "fc/FcFlasher.h"
FcFlasher fcFlasher;
#endif

HardwareSerial FcSerial(1);
SettingsStore settingsStore;
AppSettings settings;
MspClient msp(FcSerial);
MspBridge mspBridge(FcSerial, msp);
BlackmagicCamera camera;
GoProCamera* gopro = nullptr;
ICameraBackend* dji = nullptr;  // DJI R SDK (Action 4+) or DUML (Action 2, Osmo Nano)
WebUi* web = nullptr;

static constexpr int ESP_RX_PIN = FCC_MSP_RX_PIN;
static constexpr int ESP_TX_PIN = FCC_MSP_TX_PIN;
static constexpr uint32_t MSP_BAUD = 115200;

static uint32_t lastRcRequest = 0, lastApiRequest = 0, lastOsdUpdate = 0, lastRecordAttempt = 0, lastPresetAttempt = 0, lastPresetPoll = 0;
// Preset selected by the switches (-2 until the first RC frame) and a switch change waiting to load.
static int32_t lastSwitchPreset = -2, pendingPreset = -1;
static bool recordMapInitialized = false;
static bool lastAppliedRecordState = false;
static bool recordStopPending = false;
static uint32_t recordOffSince = 0;
static bool recordSwitchSeenOff = false;
static bool lastControlReady = false;
static String lastGoProRcTarget;
static uint32_t wifiStartedAt = 0;
static constexpr uint32_t WIFI_SETUP_WINDOW_MS = 90000;
static uint32_t lastDiagLog = 0;
static bool lastDiagCamConnected = false;
static bool lastDiagControlReady = false;
static wifi_mode_t lastDiagWifiMode = WIFI_MODE_NULL;

static void diagLog(const char* msg) {
    Serial.printf("[%8lu ms] %s\n", (unsigned long)millis(), msg);
}

static void diagLogState(const char* reason) {
    const CameraState& c = camera.state();
    const wifi_mode_t mode = WiFi.getMode();
    Serial.printf("[%8lu ms] STATE %-12s wifiMode=%d apIP=%s stations=%u camConnected=%d controlReady=%d camStatus=\"%s\" heap=%u\n",
                  (unsigned long)millis(), reason, (int)mode,
                  WiFi.softAPIP().toString().c_str(),
                  (unsigned)WiFi.softAPgetStationNum(),
                  c.connected ? 1 : 0, c.controlReady ? 1 : 0,
                  c.status.c_str(), (unsigned)ESP.getFreeHeap());
}

static bool recordSwitchState(bool& valid) {
    if (settings.recordOnArm) {
        valid = msp.armedFresh();
        return valid && msp.armed();
    }
    const int idx = settings.recordChannel - 1;
    valid = idx >= 0 && (size_t)idx < msp.rcCount() && msp.rcFresh();
    if (!valid) return false;
    const uint16_t value = msp.rcValue((size_t)idx);
    return settings.recordActiveHigh ? value > settings.recordThreshold : value < settings.recordThreshold;
}

// First GoPro preset whose channel is inside its range; -1 when none or no fresh RC data.
static int32_t selectedPreset() {
    if (!msp.rcFresh()) return -1;
    for (int i = 0; i < settings.presetCount; ++i) {
        const auto& p = settings.presets[i];
        const int idx = p.channel - 1;
        if (p.id < 0 || idx < 0 || (size_t)idx >= msp.rcCount()) continue;
        const uint16_t value = msp.rcValue((size_t)idx);
        if (value >= p.low && value <= p.high) return p.id;
    }
    return -1;
}

// OSD name of the GoPro's active preset; falls back to the ID when it has no name or row.
// Custom Message 3: a name typed for the active preset wins; otherwise the video mode
// read from the camera (e.g. "4K 60 LINEAR"); otherwise the preset ID.
static String goProPresetText() {
    if (!gopro) return "";
    const int32_t active = gopro->currentPreset();
    if (active >= 0)
        for (int i = 0; i < settings.presetCount; ++i)
            if (settings.presets[i].id == active && settings.presets[i].name[0]) return settings.presets[i].name;
    const String mode = gopro->videoModeText();
    if (mode.length()) return mode;
    if (!settings.presetCount) return "";
    return active < 0 ? String("PRESET --") : "PRESET " + String((long)active);
}

static String osdStatusText() {
    const CameraState& c = camera.state();
    if (!c.connected) return "CAM OFFLINE";
    if (camera.waitingForPasskey()) return "CAM ENTER PIN";
    if (c.recording) return "REC";
    if (c.controlReady || c.ready || c.paired) return "STBY";
    return "CAM WAIT";
}

static String osdMediaText() {
    const CameraState& c = camera.state();
    if (!c.connected) return "MEDIA --";
    if (c.mediaRemaining.length() && c.mediaRemaining != "--") return "MEDIA " + c.mediaRemaining;
    return "MEDIA --";
}

// Presentation only: GoPro packets are decoded in GoProCamera, never here.
static String goProStatusText(const GoProCamera::Snapshot& c) {
    if(c.stateError) return "CAM ERROR";
    if(c.connecting) return "CAM CONNECT";
    if(!c.connected) return "CAM OFF";
    if(!c.controlReady || c.recording==GoProCamera::Recording::Unknown) return "CAM ERROR";
    return c.recording==GoProCamera::Recording::Recording ? "CAM REC" : "CAM READY";
}
static String goProTimeText(uint32_t seconds) {
    char text[24];
    snprintf(text,sizeof(text),"%luH:%02lu",(unsigned long)(seconds/3600),(unsigned long)((seconds%3600)/60));
    return String(text);
}
static String goProMediaText(const GoProCamera::Snapshot& c) {
    const String battery=c.batteryPercent>=0?String(c.batteryPercent)+"%":String("--");
    const String media=c.mediaKnown?goProTimeText(c.remainingSeconds):String("--");
    return "BAT "+battery+" SD "+media;
}

static String djiStatusText(const CameraState& c) {
    if(!c.connected) return "CAM OFF";
    if(!c.controlReady) return "CAM CONNECT";
    if(c.recording) return "CAM REC";
    return c.ready ? "CAM READY" : "CAM SLEEP";  // Osmo Nano reports when it is asleep
}
static String djiMediaText(const CameraState& c) {
    const String battery=c.batteryPercent>=0?String(c.batteryPercent)+"%":String("--");
    const String media=(c.mediaRemaining.length() && c.mediaRemaining!="--")?c.mediaRemaining:String("--");
    return "BAT "+battery+" SD "+media;
}

void setup() {
    Serial.begin(115200);
    delay(250);
    diagLog("BOOT: FPVCineCam32 v0.12.0");
    Serial.printf("[%8lu ms] resetReason=%d freeHeap=%u\n", (unsigned long)millis(), (int)esp_reset_reason(), (unsigned)ESP.getFreeHeap());
    diagLog("SETTINGS: begin");
    settingsStore.begin();
    settings = settingsStore.load();
    Serial.printf("[%8lu ms] SETTINGS: autoConnect=%d savedCamera=%s\n", (unsigned long)millis(), settings.autoConnect ? 1 : 0, settings.cameraAddress.c_str());

    // Board profile from config/Board.h. Keep these fixed so wiring is predictable.
    Serial.printf("[%8lu ms] MSP: begin %s RX=GPIO%d TX=GPIO%d @%lu\n", (unsigned long)millis(), FCC_BOARD_NAME, ESP_RX_PIN, ESP_TX_PIN, (unsigned long)MSP_BAUD);
    msp.begin(ESP_RX_PIN, ESP_TX_PIN, MSP_BAUD);

    // Bring the setup AP up before starting BLE. Wi-Fi and BLE share the chip's
    // 2.4 GHz radio, so giving SoftAP a clean head start makes setup discovery
    // more predictable without changing the proven Blackmagic BLE control path.
    uint64_t mac = ESP.getEfuseMac();
    char ap[32]; snprintf(ap,sizeof(ap),"FPVCineCam32-%04X",(uint16_t)(mac&0xffff));
    if (settings.selectedCamera == "gopro") gopro = new GoProCamera();
    if (settings.selectedCamera == "dji") dji = new DjiActionCamera();
    if (settings.selectedCamera == "dji2") dji = new DjiAction2Camera();
    if (settings.selectedCamera == "djinano") dji = new DjiAction2Camera(true);
    web = new WebUi(settings,settingsStore,camera,msp,gopro,dji);
    Serial.printf("[%8lu ms] WIFI: starting SoftAP %s\n", (unsigned long)millis(), ap);
    web->begin(ap);
#ifdef FCC_FC_FLASHER
    fcFlasher.attach(web->http());
#endif
    mspBridge.begin();
    wifiStartedAt = millis();
    diagLogState("after AP");
    delay(750);
    diagLogState("AP +750ms");

    if (settings.selectedCamera == "blackmagic") {
    diagLog("BLE: camera.begin");
    camera.begin();
    diagLog("BLE: initialized");
    camera.setSavedTarget(settings.cameraAddress, settings.cameraAddressType);

    if (settings.autoConnect && settings.cameraAddress.length()) {
        diagLog("BLE: queue saved camera reconnect");
        camera.connectTo(settings.cameraAddress,settings.cameraAddressType);
    } else {
        diagLog("BLE: no saved auto-connect target");
    }
    }
    if (gopro) gopro->begin(settings.cameraAddress);
    if (dji) dji->begin();
    msp.requestApiVersion();
    diagLogState("setup done");
}

void loop() {
    mspBridge.loop();
    msp.loop();
    if (settings.selectedCamera == "blackmagic") camera.loop();
    if (gopro) gopro->loop();
    if (dji) dji->loop();
    if(web) web->loop();

    const uint32_t now=millis();

    // Diagnostic-only logging. No control behavior is changed from v0.10.
    const CameraState& diagCam = camera.state();
    const wifi_mode_t diagMode = WiFi.getMode();
    if (diagCam.connected != lastDiagCamConnected || diagCam.controlReady != lastDiagControlReady || diagMode != lastDiagWifiMode) {
        lastDiagCamConnected = diagCam.connected;
        lastDiagControlReady = diagCam.controlReady;
        lastDiagWifiMode = diagMode;
        diagLogState("state change");
    }
    if (now - lastDiagLog >= 5000) {
        lastDiagLog = now;
        diagLogState("periodic");
    }
    if(now-lastRcRequest>=100){ lastRcRequest=now; msp.requestRc(); msp.requestStatus(); }
    if(now-lastApiRequest>=5000){ lastApiRequest=now; msp.requestApiVersion(); }

    bool mappingValid = false;
    bool switchOn = recordSwitchState(mappingValid);
    // Betaflight reports AUX channels as 1500 until the receiver links, which can read as REC.
    // Like Betaflight's arm switch, REC is ignored after power-up until the switch has been seen off.
    if (mappingValid && !switchOn) recordSwitchSeenOff = true;
    if (!recordSwitchSeenOff) switchOn = false;
    // Hold REC for the stop delay after the switch turns off. Turning it back on within the
    // delay just cancels the pending STOP, so the current clip continues instead of a new one.
    if (switchOn) recordStopPending = false;
    else if (mappingValid && !recordStopPending && lastAppliedRecordState) { recordStopPending = true; recordOffSince = now; }
    const bool holdingRec = recordStopPending && now - recordOffSince < (uint32_t)settings.recordStopDelaySec * 1000UL;
    const bool desiredRecordState = switchOn || holdingRec;
    const CameraState& c = camera.state();

    // When the camera control link comes back, re-apply the physical switch position once.
    // This avoids losing a REC/STOP state across camera reconnect/authentication.
    const bool useGoPro = settings.selectedCamera == "gopro" && gopro;
    const bool useDji = dji != nullptr;
    const bool controlReady = useGoPro ? gopro->snapshot().controlReady : (useDji ? dji->state().controlReady : c.controlReady);
    const String goProTarget = useGoPro ? gopro->activeCameraId() : String("");
    if (controlReady && (!lastControlReady || (useGoPro && goProTarget != lastGoProRcTarget))) recordMapInitialized = false;
    lastControlReady = controlReady;
    lastGoProRcTarget = goProTarget;

    // A preset loads only when the switches move into a different range, so a preset picked on the
    // camera stays until the pilot flips a switch. The position at boot is taken as-is.
    const bool useDjiPresets = settings.selectedCamera == "dji" && dji;  // R SDK cameras only
    if ((useGoPro || useDjiPresets) && msp.rcFresh()) {
        const int32_t selected = selectedPreset();
        if (lastSwitchPreset == -2) lastSwitchPreset = selected;
        else if (selected != lastSwitchPreset) { lastSwitchPreset = selected; if (selected >= 0) pendingPreset = selected; }
    }
    // Loads wait until the camera is idle and the record switch is off, so they never delay REC.
    const bool goProIdle = useGoPro && controlReady && !desiredRecordState && gopro->snapshot().recording == GoProCamera::Recording::Standby;
    if (goProIdle && pendingPreset >= 0 && now - lastPresetAttempt >= 1000) {
        lastPresetAttempt = now;
        if (gopro->loadPreset(goProTarget, pendingPreset)) { diagLog("RC -> GoPro preset"); pendingPreset = -1; }
    }
    const bool djiIdle = useDjiPresets && controlReady && !desiredRecordState && !dji->state().recording;
    if (djiIdle && pendingPreset >= 0 && now - lastPresetAttempt >= 1000) {
        lastPresetAttempt = now;
        if (dji->requestPreset(pendingPreset)) { diagLog("RC -> DJI custom mode"); pendingPreset = -1; }
    }
    // Keep the OSD preset name in step with presets picked on the camera itself.
    if (goProIdle && now - lastPresetPoll >= 5000) {
        lastPresetPoll = now;
        gopro->readPreset();
    }

    if ((settings.selectedCamera == "blackmagic" || useGoPro || useDji) && mappingValid && controlReady) {
        const bool changed = !recordMapInitialized || desiredRecordState != lastAppliedRecordState;
        if (changed && now-lastRecordAttempt >= 300) {
            lastRecordAttempt = now;
            bool accepted=false;
            if(useGoPro) accepted=gopro->setShutter(goProTarget, desiredRecordState);
            else if(useDji) accepted=dji->setRecording(desiredRecordState);
            else accepted=camera.setRecording(desiredRecordState);
            if (accepted) {
                if (useGoPro) diagLog(desiredRecordState ? "RC -> GoPro REC" : "RC -> GoPro STOP");
                if (useDji) diagLog(desiredRecordState ? "RC -> DJI REC" : "RC -> DJI STOP");
                lastAppliedRecordState = desiredRecordState;
                recordMapInitialized = true;
            }
        }
    }

    if(now-lastOsdUpdate>=500){
        lastOsdUpdate=now;
        if(gopro){
            const auto state=gopro->snapshot();
            // Configurator Custom Message 1 and 2 use internal slots 0 and 1.
            msp.setCustomText(0,goProStatusText(state));
            msp.setCustomText(1,goProMediaText(state));
            msp.setCustomText(2,goProPresetText());
        }else if(dji){
            const CameraState& state=dji->state();
            // Use the same two operator-facing OSD slots as GoPro.
            msp.setCustomText(0,djiStatusText(state));
            msp.setCustomText(1,djiMediaText(state));
            // Custom Message 3: name typed for the active custom mode, else the video mode.
            String modeText=state.videoMode;
            const int32_t active=dji->currentPreset();
            if(active>=0)for(int i=0;i<settings.presetCount;++i)if(settings.presets[i].id==active&&settings.presets[i].name[0]){modeText=settings.presets[i].name;break;}
            msp.setCustomText(2,modeText);
        }else{
        msp.setCustomText(settings.osdSlot, osdStatusText());
        // The next Custom Message slot carries decoded Pocket 4K remaining
        // record duration from category 9 / parameter 2 telemetry.
        if (settings.osdSlot < 3) msp.setCustomText(settings.osdSlot + 1, osdMediaText());
        }
    }

    // Setup Wi-Fi is temporary. If nobody joins the AP within 90 seconds,
    // shut Wi-Fi down and leave BLE + MSP + OSD running. If a phone/laptop is
    // connected, keep setup alive until it disconnects or the user presses
    // "Disable Wi-Fi now" in the configurator. Wi-Fi returns on every reboot.
    if (web && web->active() && (now - wifiStartedAt >= WIFI_SETUP_WINDOW_MS) && WiFi.softAPgetStationNum() == 0) {
        diagLog("WIFI: 90s idle timeout -> stop");
        web->stopWifi();
    }

    delay(2);
}
