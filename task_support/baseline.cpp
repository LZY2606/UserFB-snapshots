#include "unit_test_1.h"
#include "unit_test_5.h"
#include "unit_test_6.h"
#include "unit_test_8.h"
#include <cstdio>

int main()
{
    UnitTest1 basic;
    UnitTest5 boundaries;
    UnitTest6 clocks;
    UnitTest8 continuity;
    if (!basic.runTest() || !boundaries.runTest() || !clocks.runTest() || !continuity.runTest())
        return 1;
    std::puts("TS_MUX_DEMUX upstream_cases=1,5,6,8 COMPLETE");
}
