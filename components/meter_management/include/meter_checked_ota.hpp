#pragma once

#include "device_ota/transaction.hpp"

namespace meter {
class CheckedOtaTarget final : public device_ota::OtaTarget {
public:
    CheckedOtaTarget(device_ota::OtaTarget& target,bool (*compatible)(void*),void* context)
        : target_(target),compatible_(compatible),context_(context) {}
    bool begin(size_t size) override { return target_.begin(size); }
    bool write(const void* data,size_t size) override { return target_.write(data,size); }
    bool finish() override { return target_.finish()&&compatible_&&compatible_(context_); }
    size_t image_size() const override { return target_.image_size(); }
    void reject_image() override { target_.reject_image(); }
    void abort() override { target_.abort(); }
    device_ota::OtaSelectionPreparation prepare_selection() override { return target_.prepare_selection(); }
    bool select() override { return target_.select(); }
private:
    device_ota::OtaTarget& target_;
    bool (*compatible_)(void*);
    void* context_;
};
}
