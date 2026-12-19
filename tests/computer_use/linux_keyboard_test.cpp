#include <gtest/gtest.h>

#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
#include "computer_use/linux_keyboard.hpp"
TEST(ComputerUseLinuxKeyboard, ParsesNamedKeysAndExplicitModifiers) {
    using namespace acecode::computer_use::linux_keyboard;
    const auto command = parse_key_chord("Ctrl+Shift+Enter");
    ASSERT_TRUE(static_cast<bool>(command)) << command.error;
    EXPECT_EQ(command.modifiers.size(), 2U);
    EXPECT_EQ(command.key, XK_Return);
    const auto ctrl = parse_key_chord("control_r+period");
    ASSERT_TRUE(static_cast<bool>(ctrl)) << ctrl.error;
    EXPECT_EQ(ctrl.modifiers, (std::vector<unsigned long>{XK_Control_R}));
    EXPECT_EQ(ctrl.key, XK_period);
    const auto function = parse_key_chord("F24");
    ASSERT_TRUE(static_cast<bool>(function)) << function.error;
    EXPECT_EQ(function.key, XK_F24);
    const auto keypad = parse_key_chord("Numpad_Add");
    ASSERT_TRUE(static_cast<bool>(keypad)) << keypad.error;
    EXPECT_EQ(keypad.key, XK_KP_Add);
    const auto digit = parse_key_chord("a");
    ASSERT_TRUE(static_cast<bool>(digit)) << digit.error;
    EXPECT_EQ(digit.key, static_cast<unsigned long>('a'));
}

TEST(ComputerUseLinuxKeyboard, RejectsDuplicateMisplacedAndUnknownTokens) {
    using namespace acecode::computer_use::linux_keyboard;
    for (const auto* value : {"", "Ctrl", "Ctrl+", "Ctrl++A", "Ctrl+Control+A", "A+Shift",
                              "Left+Right", "UnknownKey", "F25", "NumpadEnterExtra"}) {
        const auto chord = parse_key_chord(value);
        EXPECT_FALSE(static_cast<bool>(chord)) << value;
        EXPECT_FALSE(chord.error.empty()) << value;
    }
}
#endif
