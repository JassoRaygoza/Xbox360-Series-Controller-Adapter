#include "../plugin/WirelessCore.h"
#include "../plugin/GuideButtonPulse.h"
#include <assert.h>
#include <stdio.h>
int main() {
    Wireless::Store store;Wireless::GuideButtonPulse pulse;
    unsigned char report[Wireless::ReportBytes]={};
    Wireless::Snapshot oldBinding,newBinding,sameUserRebound,normalUpdate;
    assert(store.Publish(0,0,report,true)&&store.Read(0,oldBinding));
    assert(oldBinding.active&&oldBinding.user==0&&oldBinding.generation==1);
    pulse.Report(0,oldBinding.user,oldBinding.generation,true);
    pulse.Reset(0);assert(store.Publish(0,0,0,false));
    assert(store.Publish(0,1,report,true)&&store.Read(0,newBinding));
    assert(newBinding.generation!=oldBinding.generation);
    pulse.Report(0,newBinding.user,newBinding.generation,true);
    assert(!pulse.Take(0,oldBinding.user,oldBinding.generation));
    assert(pulse.Take(0,newBinding.user,newBinding.generation));
    pulse.Reset(0);assert(store.Publish(0,0,0,false));
    assert(store.Publish(0,1,report,true)&&store.Read(0,sameUserRebound));
    assert(sameUserRebound.generation!=newBinding.generation);
    pulse.Report(0,sameUserRebound.user,sameUserRebound.generation,true);
    assert(!pulse.Take(0,newBinding.user,newBinding.generation));
    assert(pulse.Take(0,sameUserRebound.user,sameUserRebound.generation));
    assert(store.Publish(0,1,report,true)&&store.Read(0,normalUpdate));
    assert(normalUpdate.generation==sameUserRebound.generation);
    assert(!pulse.Take(0,1,0));assert(!pulse.Take(0,4,1));
    puts("PASS: stale users and generations cannot steal rebound Guide pulses");
}
