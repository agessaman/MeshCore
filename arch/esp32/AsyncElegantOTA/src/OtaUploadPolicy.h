#pragma once

namespace OtaUploadPolicy {

// Only a 200 response arms the deferred restart.
inline int completionStatus(bool owner, bool busy, bool committed, bool hasError) {
    if (!owner) return busy ? 409 : 400;
    return committed && !hasError ? 200 : 500;
}

}  // namespace OtaUploadPolicy
