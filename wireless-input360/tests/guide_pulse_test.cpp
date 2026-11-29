#include "../plugin/GuideButtonPulse.h"
#include <assert.h>
#include <atomic>
#include <thread>
#include <vector>
#include <stdio.h>

int main() {
    Wireless::GuideButtonPulse pulse;
    for(unsigned slot=0;slot<4;++slot)assert(!pulse.Take(slot,slot,1));
    pulse.Report(0,0,1,true);assert(pulse.Take(0,0,1));
    for(unsigned i=0;i<10000;++i){pulse.Report(0,0,1,true);assert(!pulse.Take(0,0,1));}
    pulse.Report(0,0,1,false);pulse.Report(0,0,1,true);assert(pulse.Take(0,0,1));
    pulse.Report(1,1,1,true);assert(!pulse.Take(0,0,1));assert(pulse.Take(1,1,1));
    pulse.Report(2,2,1,true);pulse.Report(2,2,1,false);assert(pulse.Take(2,2,1));assert(!pulse.Take(2,2,1));
    pulse.Reset(0);assert(!pulse.Take(0,0,1));pulse.Report(0,0,1,true);assert(pulse.Take(0,0,1));
    pulse.Report(3,3,1,true);pulse.Reset(3);assert(!pulse.Take(3,3,1));
    pulse.Report(99,0,1,true);pulse.Reset(99);assert(!pulse.Take(99,0,1));
    pulse.Reset(0);pulse.Report(0,0,1,true);
    std::atomic<unsigned> sent(0);std::vector<std::thread> consumers;
    for(unsigned i=0;i<16;++i)consumers.emplace_back([&](){
        for(unsigned n=0;n<1000;++n)if(pulse.Take(0,0,1))++sent;
    });
    for(auto& consumer:consumers)consumer.join();
    assert(sent==1);
    puts("PASS: held Guide, release/repress, disconnected slot, independent users and concurrent consumers");
}
