#include "unity.h"
#include "pool_user.h"

TEST_CASE("Factory accounts and invalid pool users cannot mine", "[stratum]")
{
    TEST_ASSERT_FALSE(pool_user_is_configured(NULL));
    TEST_ASSERT_FALSE(pool_user_is_configured(""));
    TEST_ASSERT_FALSE(pool_user_is_configured("  "));
    TEST_ASSERT_FALSE(pool_user_is_configured("account\nworker"));
    TEST_ASSERT_FALSE(pool_user_is_configured("account\"worker"));
    TEST_ASSERT_FALSE(pool_user_is_configured("replace-this-with-your-btc-address.bitaxe"));
    TEST_ASSERT_FALSE(pool_user_is_configured("bc1qnp980s5fpp8l94p5cvttmtdqy8rvrq74qly2yrfmzkdsntqzlc5qkc4rkq"));
    TEST_ASSERT_FALSE(pool_user_is_configured("bc1ps34xh754aryvrysgx3l6jrs74drfh2da58ptjfn6027zwsjcxfas5qvxac.bitaxe"));
    TEST_ASSERT_FALSE(pool_user_is_configured("BC1PS34XH754ARYVRYSGX3L6JRS74DRFH2DA58PTJFN6027ZWSJCXFAS5QVXAC.other"));
    TEST_ASSERT_FALSE(pool_user_is_configured("account,bc1ps34xh754aryvrysgx3l6jrs74drfh2da58ptjfn6027zwsjcxfas5qvxac"));
    TEST_ASSERT_TRUE(pool_user_is_configured("my_account.worker-1"));

    char name[257];
    memset(name, 'a', 256);
    name[256] = '\0';
    TEST_ASSERT_FALSE(pool_user_is_configured(name));
    name[255] = '\0';
    TEST_ASSERT_TRUE(pool_user_is_configured(name));
}
