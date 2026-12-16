#include <AsyncElegantOTA.h>

AsyncElegantOtaClass AsyncElegantOTA;

void AsyncElegantOtaClass::setID(const char* id){
    _id = id;
}

void AsyncElegantOtaClass::begin(AsyncWebServer *server, const char* username, const char* password){
    _server = server;

    if(strlen(username) > 0){
        _authRequired = true;
        _username = username;
        _password = password;
    }else{
        _authRequired = false;
        _username = "";
        _password = "";
    }

    _server->on("/update/identity", HTTP_GET, [&](AsyncWebServerRequest *request){
        if(_authRequired){
            if(!request->authenticate(_username.c_str(), _password.c_str())){
                return request->requestAuthentication();
            }
        }
        #if defined(ESP8266)
            request->send(200, "application/json", "{\"id\": \""+_id+"\", \"hardware\": \"ESP8266\"}");
        #elif defined(ESP32)
            request->send(200, "application/json", "{\"id\": \""+_id+"\", \"hardware\": \"ESP32\"}");
        #endif
    });

    _server->on("/update", HTTP_GET, [&](AsyncWebServerRequest *request){
        if(_authRequired){
            if(!request->authenticate(_username.c_str(), _password.c_str())){
                return request->requestAuthentication();
            }
        }
        AsyncWebServerResponse *response = request->beginResponse_P(200, "text/html", ELEGANT_HTML, ELEGANT_HTML_SIZE);
        response->addHeader("Content-Encoding", "gzip");
        request->send(response);
    });

    _server->on("/update", HTTP_POST, [&](AsyncWebServerRequest *request) {
        if (request->getResponse()) return;
        if(_authRequired){
            if(!request->authenticate(_username.c_str(), _password.c_str())){
                return request->requestAuthentication();
            }
        }
        const bool owner = _uploadRequest == request;
        const int status = OtaUploadPolicy::completionStatus(owner, uploadBusy(), _uploadCommitted, Update.hasError());
        if (status == 409) return request->send(status, "text/plain", "OTA already running");
        if (status == 400) return request->send(status, "text/plain", "OTA upload not accepted");
        if (status != 200) {
            OtaUploadPolicy::Completion::post(*this, status);
            return request->send(status, "text/plain", "FAIL");
        }

        AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", "OK");
        response->addHeader("Connection", "close");
        response->addHeader("Access-Control-Allow-Origin", "*");
        OtaUploadPolicy::Completion::post(*this, status);
        // Finished request records delivery and leaves the update alone.
        request->onDisconnect([this]() {
            _restartClientClosed.store(true, std::memory_order_release);
        });
        request->send(response);
        Serial.println("OTA: reply queued, waiting to restart");
    }, [&](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
        if (request->getResponse() || (_uploadRequest == request && _uploadCommitted)) return;
        if(_authRequired){
            if(!request->authenticate(_username.c_str(), _password.c_str())){
                return request->requestAuthentication();
            }
        }

        if (!index) {
            if (uploadBusy()) {
                return request->send(409, "text/plain", "OTA already running");
            }
            if (_progress) _progress(UploadEvent::Start, 0);
            if(!request->hasParam("MD5", true)) {
                if (_progress) _progress(UploadEvent::Failed, 0);
                return request->send(400, "text/plain", "MD5 parameter missing");
            }

            String md5 = request->getParam("MD5", true)->value();
            md5.toLowerCase();
            if (md5.length() != 32 || strspn(md5.c_str(), "0123456789abcdef") != 32) {
                if (_progress) _progress(UploadEvent::Failed, 0);
                return request->send(400, "text/plain", "MD5 parameter invalid");
            }

            #if defined(ESP8266)
                int cmd = (filename == "filesystem") ? U_FS : U_FLASH;
                Update.runAsync(true);
                size_t fsSize = ((size_t) &_FS_end - (size_t) &_FS_start);
                uint32_t maxSketchSpace = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
                if (!Update.begin((cmd == U_FS)?fsSize:maxSketchSpace, cmd)){ // Start with max available size
            #elif defined(ESP32)
                int cmd = (filename == "filesystem") ? U_SPIFFS : U_FLASH;
                if (!Update.begin(UPDATE_SIZE_UNKNOWN, cmd)) { // Start with max available size
            #endif
                Update.printError(Serial);
                if (_progress) _progress(UploadEvent::Failed, 0);
                return request->send(400, "text/plain", "OTA could not begin");
            }
            // Update.begin() clears the expected digest.
            if (!Update.setMD5(md5.c_str())) {
                Update.abort();
                if (_progress) _progress(UploadEvent::Failed, 0);
                return request->send(400, "text/plain", "MD5 parameter invalid");
            }
            _uploadRequest = request;
            request->client()->setRxTimeout(UPLOAD_IDLE_TIMEOUT_SECONDS);
            request->onDisconnect([this, request]() {
                OtaUploadPolicy::Completion::disconnect(*this, _uploadRequest == request,
                                                        _uploadCommitted, Update.isRunning());
            });
        }

        if (_uploadRequest != request) return;

        if (len && Update.write(data, len) != len) {
            releaseUpload();
            if (_progress) _progress(UploadEvent::Failed, 0);
            return request->send(400, "text/plain", "OTA write failed");
        }
        if (len && _progress) _progress(UploadEvent::Progress, index + len);

        if (final) {
            _uploadCommitted = Update.end(true) && !Update.hasError();
            if (!_uploadCommitted) {
                Update.printError(Serial);
                releaseUpload();
                if (_progress) _progress(UploadEvent::Failed, 0);
                return request->send(400, "text/plain", "Could not end OTA");
            }
            if (_progress) _progress(UploadEvent::Complete, index + len);
        }
    });
}

bool AsyncElegantOtaClass::uploadBusy() const {
    return OtaUploadPolicy::busy(_uploadRequest, Update.isRunning(), _restartPending.load(std::memory_order_acquire));
}

void AsyncElegantOtaClass::publishFailure() {
    if (_progress) _progress(UploadEvent::Failed, 0);
}

void AsyncElegantOtaClass::publishDisconnect() {
    if (_progress) _progress(UploadEvent::Disconnected, 0);
    Serial.println("OTA: abandoned upload aborted");
}

void AsyncElegantOtaClass::releaseUpload() {
    if (!_uploadCommitted && Update.isRunning()) Update.abort();
    _uploadRequest = nullptr;
    _uploadCommitted = false;
}

// deprecated, keeping for backward compatibility
void AsyncElegantOtaClass::loop() {
}

void AsyncElegantOtaClass::armDeferredRestart(bool clientClosed) {
    _restartClientClosed.store(clientClosed, std::memory_order_relaxed);
    _restartArmedMs.store(millis(), std::memory_order_relaxed);
    _restartPending.store(true, std::memory_order_release);
}

bool AsyncElegantOtaClass::restartArmed(uint32_t& armed_ms, bool& client_closed) const {
    if (!_restartPending.load(std::memory_order_acquire)) return false;
    armed_ms = _restartArmedMs.load(std::memory_order_relaxed);
    client_closed = _restartClientClosed.load(std::memory_order_acquire);
    return true;
}

// Blocking reboot for existing callers. The upload reply defers instead.
void AsyncElegantOtaClass::restart() {
    yield();
    delay(1000);
    yield();
    ESP.restart();
}

String AsyncElegantOtaClass::getID(){
    String id = "";
    #if defined(ESP8266)
        id = String(ESP.getChipId());
    #elif defined(ESP32)
        id = String((uint32_t)ESP.getEfuseMac(), HEX);
    #endif
    id.toUpperCase();
    return id;
}
