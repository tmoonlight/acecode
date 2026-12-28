#ifdef __APPLE__

#include "platform/native_ui/folder_picker.hpp"

#include <dispatch/dispatch.h>
#include <gtest/gtest.h>
#include <pthread.h>
#include <stdexcept>

namespace {

TEST(NativePickerLoop, ServicesMainQueueWhileWorkerWaitsAndReturnsItsStatus) {
    ASSERT_TRUE(pthread_main_np());
    const int status = acecode::desktop::run_with_native_picker_loop([] {
        EXPECT_FALSE(pthread_main_np());
        bool handled_on_main = false;
        dispatch_sync_f(dispatch_get_main_queue(), &handled_on_main, [](void* context) {
            *static_cast<bool*>(context) = pthread_main_np();
        });
        return handled_on_main ? 7 : 1;
    });
    EXPECT_EQ(status, 7);
}

TEST(NativePickerLoop, ShutsDownOnCancellationAndWorkerFailure) {
    EXPECT_EQ(acecode::desktop::run_with_native_picker_loop([] {
        acecode::desktop::cancel_native_pickers();
        return 0;
    }), 0);
    EXPECT_THROW(acecode::desktop::run_with_native_picker_loop([]() -> int {
        throw std::runtime_error("server startup failed");
    }), std::runtime_error);
}

} // namespace

#endif
