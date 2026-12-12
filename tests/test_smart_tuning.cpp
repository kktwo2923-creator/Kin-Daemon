#include "host_posix_shim.hpp"
#include "AutoMode.hpp"
#include "AutoFsm.hpp"
#include "JsonConfig.hpp"
#include <cstdio>
#include <ctime>
#include <limits>
#include <string>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"%d: %s\n",__LINE__,#x); return 1; } } while(0)

struct SmartTuningRuntimeTest {
    static int run() {
        std::int64_t n=-55;
        auto read=[&](const char* text) {
            return kin::readSmartDecimal(text, 0, std::numeric_limits<std::int64_t>::max(), n);
        };
        CHECK(read("301") && n==301);
        CHECK(read("9223372036854775807") && n==INT64_MAX);
        for (auto v : {"1.0","1e3","true","", "0x12", "300zz", "-1", "9223372036854775808"}) CHECK(!read(v));
        const std::string raw = R"({"bias":9007199254740993,"max":"9223372036854775807","bad":99999999999999999999,"frac":45.1,"bool":true})";
        qlib::json_view_t obj;
        CHECK(qlib::json::parse(&obj, raw.data(), raw.data()+raw.size()) == 0);
        const auto max=std::numeric_limits<std::int64_t>::max();
        CHECK(kin::readSmartConfigInteger(obj["bias"],0,max,n) && n==9007199254740993LL);
        CHECK(kin::readSmartConfigInteger(obj["max"],0,max,n) && n==max);
        for(auto key : {"bad","frac","bool","missing"}) CHECK(!kin::readSmartConfigInteger(obj[key],0,max,n));
        for(int c=0;c<=1000;c++) {
             const int old=c<350?250:c<650?250+350*(c-350)/300:600+400*(c-650)/350;
             CHECK(kin::smartTunedAlpha(820,c,-1,15)==500+(820-500)*old/1000+15);
        }
        Logger logger;
        AutoModeCtl ctl(logger);
        ctl.stateLoaded_=true;
        const auto now=std::time(nullptr);
        for(int i=0;i<12;i++){ctl.alphaRaw_[i]=500;ctl.obsX100_[i]=0;ctl.lastSeen_[i]=now;}
        ctl.alphaRaw_[6]=1000; ctl.obsX100_[6]=800;
        const auto hash=ctl.learningConfigHash();
        AutoModeCtl::Metrics m{};m.bucket=6;m.battPct=80;m.screenOn=0;m.tempC=-1;m.charging=false;
        Config::AutoMode::night_quiet_enable=false;
        auto eval=[&](std::int64_t bias,int progress){
            Config::AutoMode::battery_bias=bias;Config::AutoMode::learn_progress=progress;
            ctl.applySmartTuningConfig();return ctl.alphaFor(m);
        };
        CHECK(eval(0,1000)==1000);
        CHECK(eval(0,150)==575);
        CHECK(eval(0,900)==950);
        CHECK(eval(450,900)==1400);
        CHECK(eval(INT64_MAX,900)==std::numeric_limits<int>::max());
        CHECK(ctl.alphaRaw_[6]==1000 && ctl.obsX100_[6]==800 && Config::AutoMode::last_conf.load()==1000);
        CHECK(kin::addSmartAlpha(std::numeric_limits<int>::max(),150)==std::numeric_limits<int>::max());
        AutoFsm fsm(logger);
        const auto cap=fsm.computeCaps(std::numeric_limits<int>::max());
        CHECK(cap.minL>0 && cap.maxL>=cap.minL && cap.minB>0 && cap.maxB>=cap.minB);
        ctl.tuningRate_=0; ctl.sessBucket_=6; ctl.sessStartSec_=now-1000; ctl.sessTicks_=32; ctl.sessCharged_=false;
        ctl.modelMeta_.sampleCount=23;
        ctl.commitSession(now,64);
        CHECK(ctl.alphaRaw_[6]==1000 && ctl.obsX100_[6]==800 && ctl.modelMeta_.sampleCount==23);
        Config::AutoMode::night_quiet_enable=true;
        CHECK(ctl.learningConfigHash()==hash);
        CHECK(kin::smartTuningStatusFields(INT64_MAX,0,200,650).find("learning_weight=200\nconf_model=650\n")!=std::string::npos);
        std::puts("PASS: exact bias, actual alpha both directions, pause, caps and history preservation");
        return 0;
    }
};
int main(){return SmartTuningRuntimeTest::run();}
