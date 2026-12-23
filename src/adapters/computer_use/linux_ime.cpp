#include "linux_ime.hpp"

#include <chrono>
#include <thread>

#ifdef ACECODE_HAS_DBUS
#include <dbus/dbus.h>
#endif

namespace acecode::computer_use::linux_x11 {

struct ImeGuard::Impl {
#ifdef ACECODE_HAS_DBUS
    DBusConnection* connection = nullptr;
    bool restore = false;

    ~Impl() {
        if (connection && restore) call_void("Activate");
        if (connection) {
            dbus_connection_close(connection);
            dbus_connection_unref(connection);
            connection = nullptr;
        }
    }

    DBusMessage* call(const char* member) {
        if (!connection) return nullptr;
        DBusMessage* message = dbus_message_new_method_call(
            "org.fcitx.Fcitx5", "/controller", "org.fcitx.Fcitx.Controller1", member);
        if (!message) return nullptr;
        DBusError error;
        dbus_error_init(&error);
        DBusMessage* reply = dbus_connection_send_with_reply_and_block(connection, message, 300, &error);
        if (error.message || error.name) dbus_error_free(&error);
        dbus_message_unref(message);
        if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
            if (reply) dbus_message_unref(reply);
            return nullptr;
        }
        return reply;
    }

    bool call_void(const char* member) {
        DBusMessage* reply = call(member);
        if (!reply) return false;
        dbus_message_unref(reply);
        return true;
    }

    int call_int(const char* member) {
        DBusMessage* reply = call(member);
        if (!reply) return -1;
        int value = -1;
        DBusMessageIter iterator;
        if (dbus_message_iter_init(reply, &iterator) &&
            dbus_message_iter_get_arg_type(&iterator) == DBUS_TYPE_INT32)
            dbus_message_iter_get_basic(&iterator, &value);
        dbus_message_unref(reply);
        return value;
    }
#endif
};

ImeGuard::ImeGuard() : impl_(std::make_unique<Impl>()) {
#ifdef ACECODE_HAS_DBUS
    DBusError error;
    dbus_error_init(&error);
    impl_->connection = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!impl_->connection || dbus_error_is_set(&error)) {
        if (error.message || error.name) dbus_error_free(&error);
        if (impl_->connection) {
            dbus_connection_close(impl_->connection);
            dbus_connection_unref(impl_->connection);
            impl_->connection = nullptr;
        }
        return;
    }
    dbus_connection_set_exit_on_disconnect(impl_->connection, FALSE);
    dbus_error_init(&error);
    const dbus_bool_t has_owner = dbus_bus_name_has_owner(impl_->connection, "org.fcitx.Fcitx5", &error);
    if (!has_owner || dbus_error_is_set(&error)) {
        if (error.message || error.name) dbus_error_free(&error);
        return;
    }
    if (impl_->call_int("State") == 2 && impl_->call_void("Deactivate")) {
        impl_->restore = true;
        // Let input-method frontends observe the inactive state before keys arrive.
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
#endif
}

ImeGuard::~ImeGuard() = default;

} // namespace acecode::computer_use::linux_x11
