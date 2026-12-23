#include <gtest/gtest.h>

#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
#include "computer_use/linux_keyboard.hpp"
// 触发场景:模型给出组合键、左右修饰键、功能键和小键盘键名。
// 期望行为:解析成对应的 X11 keysym,修饰键按原样保留左右。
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

// 触发场景:只有修饰键、多余的加号、修饰键重复或放在主键后面、两个主键、不存在的键(F24 是上限)。
// 期望行为:全部拒绝并说明原因,不能猜一个键发出去。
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
