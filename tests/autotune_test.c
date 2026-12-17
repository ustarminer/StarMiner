#include <assert.h>
#include <stdio.h>
#include "autotune.h"

static AtSample good(AtPoint p) {
    return (AtSample){.chip=58,.vr=72,.vin=12000,.core=p.mv,.current=15000,
        .power=20,.rpm=2500,.hash=p.mhz*2.04f,.error=0,.actual=p.mhz,.fresh=true};
}
static void window(AtState *s) {
    AtPoint p = s->point;
    for (int i=0;i<AT_WINDOW;i++) at_sample(s, good(p));
}
int main(void) {
    for (AtProfile p=AT_ECO;p<=AT_PERFORMANCE;p++) {
        AtState s;
        at_begin(&s,p);
        for (int i=0;i<30 && s.phase==AT_TESTING;i++) {
            assert(at_point_valid(s.point));
            assert(s.point.mhz<=at_max_mhz(p));
            window(&s);
        }
        assert(s.phase==AT_STABLE && s.has_stable);
        assert(s.point.mhz==at_max_mhz(p) && s.point.mv==1060);
    }
    AtState s;
    at_begin(&s,AT_BALANCED);
    window(&s);
    assert(s.stable.mhz==525 && s.point.mhz==550);
    for (int i=0;i<AT_SETTLE;i++) at_sample(&s,good(s.point));
    AtSample bad=good(s.point);bad.hash=100;
    at_sample(&s,bad);
    assert(s.phase==AT_ROLLBACK && s.point.mhz==525);
    window(&s);
    assert(s.phase==AT_STABLE);
    bad=good(s.point);bad.chip=70;
    at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_PERFORMANCE);
    bad=good(s.point);bad.vin=NAN;
    at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_ECO);
    bad=good(s.point);bad.fresh=false;
    for(int i=0;i<20;i++) at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_PERFORMANCE);
    window(&s);
    bad=good(s.point);bad.power=27.5f;
    for(int i=0;i<5;i++) at_sample(&s,bad);
    assert(s.phase==AT_ROLLBACK && s.point.mhz==525);
    at_begin(&s,AT_BALANCED);
    bad=good(s.point);bad.current=22000;
    at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_BALANCED);
    bad=good(s.point);bad.rpm=0;
    for(int i=0;i<20;i++) at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_ECO);
    window(&s);
    window(&s);
    window(&s);
    assert(s.point.mv < s.stable.mv);
    for(int i=0;i<AT_SETTLE;i++) at_sample(&s,good(s.point));
    bad=good(s.point);bad.vr=86;
    at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_ECO);
    s.efficient=true;
    for (int i=0;i<15 && s.phase==AT_TESTING;i++) {
        AtSample sample=good(s.point);
        sample.power=s.point.mhz==450?16:21;
        for(int j=0;j<AT_WINDOW;j++) at_sample(&s,sample);
    }
    assert(s.phase==AT_ROLLBACK && s.point.mhz==450 && s.best_jth>0);
    at_begin(&s,AT_BALANCED);
    s.cap=19;
    for(int j=0;j<5;j++) at_sample(&s,good(s.point));
    assert(s.phase==AT_HALTED);
    at_begin(&s,AT_PERFORMANCE);
    s.quiet=true;
    s.point.mhz=450;
    for(int i=0;i<15 && s.phase==AT_TESTING;i++){
        window(&s);
        assert(s.point.mhz<=450);
    }
    assert(s.phase==AT_STABLE);
    at_begin(&s,AT_ECO);
    bad=good(s.point);
    bad.rpm=NAN;
    for(int i=0;i<15;i++) at_sample(&s,bad);
    assert(s.phase==AT_HALTED);
    puts("AutoTune tests passed");
}
