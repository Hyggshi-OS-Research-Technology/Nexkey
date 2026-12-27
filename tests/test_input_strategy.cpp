// Runtime policy for choosing direct replacement or preedit.

#include "TestHarness.hpp"

#include "nexkey/InputStrategy.hpp"

TEST(input_strategy_requires_all_safe_capabilities)
{
    const nexkey::InputCapabilities complete{
        .surrounding_text = true,
        .delete_surrounding = true,
        .commit_text = true,
        .collapsed_cursor = true,
    };
    EXPECT_TRUE(nexkey::choose_input_strategy(true, complete).is_direct());

    auto missing_surrounding = complete;
    missing_surrounding.surrounding_text = false;
    EXPECT_FALSE(nexkey::choose_input_strategy(true, missing_surrounding).is_direct());

    auto missing_delete = complete;
    missing_delete.delete_surrounding = false;
    EXPECT_FALSE(nexkey::choose_input_strategy(true, missing_delete).is_direct());

    auto missing_commit = complete;
    missing_commit.commit_text = false;
    EXPECT_FALSE(nexkey::choose_input_strategy(true, missing_commit).is_direct());

    auto selected_text = complete;
    selected_text.collapsed_cursor = false;
    EXPECT_FALSE(nexkey::choose_input_strategy(true, selected_text).is_direct());
}

TEST(input_strategy_respects_user_preedit_setting)
{
    const nexkey::InputCapabilities complete{
        .surrounding_text = true,
        .delete_surrounding = true,
        .commit_text = true,
        .collapsed_cursor = true,
    };
    EXPECT_FALSE(nexkey::choose_input_strategy(false, complete).is_direct());
}
