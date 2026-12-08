#include "UsbFc.h"

static constexpr size_t BULK_SIZE = 512;

const char* UsbFc::kindName(Kind k) {
    switch (k) {
    case Kind::Vcp: return "vcp";
    case Kind::Dfu: return "dfu";
    case Kind::Other: return "other";
    default: return "none";
    }
}

bool UsbFc::begin() {
    if (client) return true;
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
    // The console shares this USB port; once host mode takes it, never wait on console writes.
    Serial.setTxTimeoutMs(0);
#endif
    usb_host_config_t hostCfg = {};
    hostCfg.intr_flags = ESP_INTR_FLAG_LEVEL1;
    if (usb_host_install(&hostCfg) != ESP_OK) return false;
    xTaskCreate(libTask, "usbLib", 4096, nullptr, 2, nullptr);

    usb_host_client_config_t clientCfg = {};
    clientCfg.is_synchronous = false;
    clientCfg.max_num_event_msg = 5;
    clientCfg.async.client_event_callback = onClientEvent;
    clientCfg.async.callback_arg = this;
    usb_host_client_handle_t h = nullptr;
    if (usb_host_client_register(&clientCfg, &h) != ESP_OK) return false;
    done = xSemaphoreCreateBinary();
    if (!done ||
        usb_host_transfer_alloc(USB_SETUP_PACKET_SIZE + MAX_CONTROL_DATA + 64, 0, &ctrl) != ESP_OK ||
        usb_host_transfer_alloc(BULK_SIZE, 0, &bulkIn) != ESP_OK ||
        usb_host_transfer_alloc(BULK_SIZE, 0, &bulkOut) != ESP_OK) return false;
    client = h;
    xTaskCreate(clientTask, "usbClient", 4096, this, 3, nullptr);
    return true;
}

void UsbFc::libTask(void*) {
    for (;;) { uint32_t flags = 0; usb_host_lib_handle_events(portMAX_DELAY, &flags); }
}

void UsbFc::clientTask(void* arg) {
    UsbFc* self = static_cast<UsbFc*>(arg);
    for (;;) usb_host_client_handle_events(self->client, portMAX_DELAY);
}

void UsbFc::onClientEvent(const usb_host_client_event_msg_t* msg, void* arg) {
    // New devices are picked up by polling the address list in kind().
    if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) static_cast<UsbFc*>(arg)->devGone = true;
}

void UsbFc::onTransfer(usb_transfer_t* t) {
    UsbFc* self = static_cast<UsbFc*>(t->context);
    self->inFlight = nullptr;
    xSemaphoreGive(self->done);
}

UsbFc::Kind UsbFc::kind() {
    if (!client) return Kind::None;
    if (devGone) { devGone = false; close(); }
    if (!dev) {
        uint8_t addrs[4]; int n = 0;
        if (usb_host_device_addr_list_fill(4, addrs, &n) == ESP_OK && n > 0) open(addrs[0]);
    }
    return current;
}

bool UsbFc::waitFor(Kind wanted, uint32_t timeoutMs) {
    const uint32_t start = millis();
    do {
        if (kind() == wanted) return true;
        delay(50);
    } while (millis() - start < timeoutMs);
    return false;
}

void UsbFc::close() {
    for (int i = 0; inFlight && i < 100; ++i) delay(10);  // a gone device completes its transfers with NO_DEVICE
    if (dev) {
        for (uint8_t i = 0; i < claimedCount; ++i) usb_host_interface_release(client, dev, claimed[i]);
        usb_host_device_close(client, dev);
    }
    dev = nullptr; claimedCount = 0; current = Kind::None; layout = ""; transferSize = 0;
}

bool UsbFc::open(uint8_t addr) {
    if (usb_host_device_open(client, addr, &dev) != ESP_OK) { dev = nullptr; return false; }
    if (!inspect()) current = Kind::Other;  // keep it open so we don't retry it in a loop
    return true;
}

bool UsbFc::inspect() {
    const usb_config_desc_t* cfg = nullptr;
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || !cfg) return false;
    bool haveData = false, haveDfu = false, inDfuIf = false, inDataIf = false;
    uint8_t dataIf = 0, dfuString = 0;
    int offset = 0;
    const usb_standard_desc_t* d = reinterpret_cast<const usb_standard_desc_t*>(cfg);
    while ((d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset)) != nullptr) {
        const uint8_t type = d->bDescriptorType;
        if (type == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t* i = reinterpret_cast<const usb_intf_desc_t*>(d);
            inDfuIf = inDataIf = false;
            if (i->bInterfaceClass == 0x02) commIf = i->bInterfaceNumber;
            if (i->bInterfaceClass == 0x0A && !haveData) { inDataIf = true; dataIf = i->bInterfaceNumber; epIn = epOut = 0; }
            if (i->bInterfaceClass == 0xFE && i->bInterfaceSubClass == 0x01 && i->bAlternateSetting == 0 && !haveDfu) {
                inDfuIf = haveDfu = true; dfuIf = i->bInterfaceNumber; dfuString = i->iInterface;
            }
        } else if (type == USB_B_DESCRIPTOR_TYPE_ENDPOINT && inDataIf) {
            const usb_ep_desc_t* e = reinterpret_cast<const usb_ep_desc_t*>(d);
            if ((e->bmAttributes & 0x03) != 0x02) continue;  // bulk only
            if (e->bEndpointAddress & 0x80) { epIn = e->bEndpointAddress; epInMps = e->wMaxPacketSize & 0x7ff; }
            else epOut = e->bEndpointAddress;
            haveData = epIn && epOut;
        } else if (type == 0x21 && inDfuIf && d->bLength >= 7) {  // DFU functional descriptor
            const uint8_t* b = reinterpret_cast<const uint8_t*>(d);
            transferSize = (uint16_t)(b[5] | (b[6] << 8));
        }
    }
    if (haveDfu) {
        if (usb_host_interface_claim(client, dev, dfuIf, 0) != ESP_OK) return false;
        claimed[claimedCount++] = dfuIf;
        layout = readString(dfuString);
        if (!transferSize) transferSize = 1024;
        current = Kind::Dfu;
        return true;
    }
    if (haveData) {
        if (usb_host_interface_claim(client, dev, dataIf, 0) != ESP_OK) return false;
        claimed[claimedCount++] = dataIf;
        // 115200 8N1 and DTR/RTS on; Betaflight ignores the rate but some VCP stacks wait for DTR.
        uint8_t coding[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8};
        control(0x21, 0x20, 0, commIf, coding, sizeof(coding));
        control(0x21, 0x22, 0x03, commIf, nullptr, 0);
        current = Kind::Vcp;
        return true;
    }
    return false;
}

String UsbFc::readString(uint8_t index) {
    if (!index) return "";
    uint8_t buf[256]; int got = 0;
    if (!control(0x80, 0x06, (uint16_t)(0x0300 | index), 0x0409, buf, 255, &got) || got < 2) return "";
    String s;
    const int len = min(got, (int)buf[0]);
    for (int i = 2; i + 1 < len; i += 2) s += (char)(buf[i + 1] ? '?' : buf[i]);
    return s;
}

bool UsbFc::run(usb_transfer_t* t, uint32_t timeoutMs, bool isControl) {
    if (inFlight) return false;  // an earlier transfer timed out and was never completed
    xSemaphoreTake(done, 0);     // drop a late completion signal
    t->device_handle = dev;
    t->callback = onTransfer;
    t->context = this;
    inFlight = t;
    if ((isControl ? usb_host_transfer_submit_control(client, t) : usb_host_transfer_submit(t)) != ESP_OK) { inFlight = nullptr; return false; }
    if (xSemaphoreTake(done, pdMS_TO_TICKS(timeoutMs)) == pdTRUE) return t->status == USB_TRANSFER_STATUS_COMPLETED;
    // The host library has no transfer timeouts: cancel bulk transfers by halting the endpoint.
    if (!isControl) {
        usb_host_endpoint_halt(dev, t->bEndpointAddress);
        usb_host_endpoint_flush(dev, t->bEndpointAddress);
        usb_host_endpoint_clear(dev, t->bEndpointAddress);
    }
    xSemaphoreTake(done, pdMS_TO_TICKS(1000));
    return false;
}

bool UsbFc::control(uint8_t reqType, uint8_t request, uint16_t value, uint16_t index, uint8_t* data, uint16_t len, int* got) {
    if (!dev || len > MAX_CONTROL_DATA) return false;
    usb_setup_packet_t* s = reinterpret_cast<usb_setup_packet_t*>(ctrl->data_buffer);
    s->bmRequestType = reqType; s->bRequest = request; s->wValue = value; s->wIndex = index; s->wLength = len;
    const bool in = reqType & 0x80;
    if (!in && len) memcpy(ctrl->data_buffer + USB_SETUP_PACKET_SIZE, data, len);
    ctrl->num_bytes = USB_SETUP_PACKET_SIZE + len;  // IDF requires exactly setup + wLength
    ctrl->bEndpointAddress = 0;
    if (!run(ctrl, 3000, true)) return false;
    const int n = max(0, ctrl->actual_num_bytes - (int)USB_SETUP_PACKET_SIZE);
    if (in && n) memcpy(data, ctrl->data_buffer + USB_SETUP_PACKET_SIZE, min(n, (int)len));
    if (got) *got = min(n, (int)len);
    return true;
}

bool UsbFc::dfuRequest(bool in, uint8_t request, uint16_t value, uint8_t* data, uint16_t len, int* got) {
    return current == Kind::Dfu && control(in ? 0xA1 : 0x21, request, value, dfuIf, data, len, got);
}

bool UsbFc::vcpWrite(const char* data, size_t len) {
    if (current != Kind::Vcp) return false;
    while (len) {
        const size_t n = min(len, BULK_SIZE);
        memcpy(bulkOut->data_buffer, data, n);
        bulkOut->num_bytes = n;
        bulkOut->bEndpointAddress = epOut;
        if (!run(bulkOut, 1000, false)) return false;
        data += n; len -= n;
    }
    return true;
}

int UsbFc::vcpRead(uint8_t* buf, size_t max, uint32_t timeoutMs) {
    if (current != Kind::Vcp) return -1;
    const size_t n = (min(max, BULK_SIZE) / epInMps) * epInMps;  // IN size must be a multiple of the packet size
    if (!n) return -1;
    bulkIn->num_bytes = n;
    bulkIn->bEndpointAddress = epIn;
    if (!run(bulkIn, timeoutMs, false)) return bulkIn->status == USB_TRANSFER_STATUS_CANCELED ? 0 : (devGone ? -1 : 0);
    memcpy(buf, bulkIn->data_buffer, bulkIn->actual_num_bytes);
    return bulkIn->actual_num_bytes;
}
