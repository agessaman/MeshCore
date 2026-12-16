#ifndef AsyncElegantOTA_h
#define AsyncElegantOTA_h

#warning AsyncElegantOTA library is deprecated, Please consider moving to newer ElegantOTA library which now comes with an Async Mode. Learn More: https://docs.elegantota.pro/async-mode/ 

#include "Arduino.h"
#include "stdlib_noniso.h"
#include <atomic>
#include "OtaUploadPolicy.h"

#if defined(ESP8266)
    #include "ESP8266WiFi.h"
    #include "ESPAsyncTCP.h"
    #include "flash_hal.h"
    #include "FS.h"
#elif defined(ESP32)
    #include "WiFi.h"
    #include "AsyncTCP.h"
    #include "Update.h"
#endif

#include "Hash.h"
#include "ESPAsyncWebServer.h"
#include "FS.h"

#include "elegantWebpage.h"


class AsyncElegantOtaClass{

    public:
        enum class UploadEvent { Start, Progress, Complete, Failed, Disconnected };
        using ProgressCallback = void (*)(UploadEvent, size_t);
        void onProgress(ProgressCallback callback) { _progress = callback; }

        void
            setID(const char* id),
            begin(AsyncWebServer *server, const char* username = "", const char* password = ""),
            loop(),
            restart();

        // False when no deferred restart is waiting on the main loop.
        bool restartArmed(uint32_t& armed_ms, bool& client_closed) const;

    private:
        ProgressCallback _progress = nullptr;
        AsyncWebServer *_server;
        // Upload ownership is confined to the AsyncTCP task.
        AsyncWebServerRequest *_uploadRequest = nullptr;
        bool _uploadCommitted = false;
        static const uint32_t UPLOAD_IDLE_TIMEOUT_SECONDS = 60;
        // Written on the AsyncTCP task, read on the main loop.
        std::atomic<bool> _restartPending{false};
        std::atomic<bool> _restartClientClosed{false};
        std::atomic<uint32_t> _restartArmedMs{0};

        bool uploadBusy() const;
        friend struct OtaUploadPolicy::Completion;
        void publishFailure();
        void publishDisconnect();
        void releaseUpload();
        void armDeferredRestart(bool clientClosed);

        String getID();

        String _id = getID();
        String _username = "";
        String _password = "";
        bool _authRequired = false;

};

extern AsyncElegantOtaClass AsyncElegantOTA;

#endif
