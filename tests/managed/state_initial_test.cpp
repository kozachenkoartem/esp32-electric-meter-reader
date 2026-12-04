extern "C" {
#include "meter_state.h"
}
#include <cassert>
#include <cstring>
#include "runtime.hpp"

int main(int argc,char** argv)
{
    assert(argc==2&&!meter_state_init());
    const bool expected=std::strcmp(argv[1],"missing")==0;
    assert(meter_state_can_commission()==expected);
    meter_snapshot_t state;meter_state_snapshot(&state);
    assert(!state.absolute_valid&&!state.write_allowed);
    assert(std::strcmp(state.storage_state,expected ? "RESTORING" : "CONFIG_MISMATCH")==0 ||
           (!expected&&std::strcmp(state.storage_state,"RESTORING")==0));
    fake_runtime::stop();
}
