#pragma once

namespace OtaUploadPolicy {

inline bool busy(bool hasOwner, bool running, bool restartPending) {
    return hasOwner || running || restartPending;
}

inline int completionStatus(bool owner, bool busy, bool committed, bool hasError) {
    if (!owner) return busy ? 409 : 400;
    return committed && !hasError ? 200 : 500;
}

struct Completion {
    template<class Upload>
    static void post(Upload& upload, int status) {
        if (status == 200) upload.armDeferredRestart(false);
        else if (status == 500) upload.publishFailure();
        else return;
        upload.releaseUpload();
    }

    template<class Upload>
    static void disconnect(Upload& upload, bool owner, bool committed, bool running) {
        if (!owner) return;
        // The final file callback can commit before the POST handler runs.
        if (committed) upload.armDeferredRestart(true);
        upload.releaseUpload();
        if (!committed && running) upload.publishDisconnect();
    }
};

}  // namespace OtaUploadPolicy
