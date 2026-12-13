    // AMESDK assigns zero to the first device. Bit 31 marks a failed CREATE.
    static constexpr ULONG invalidAmeHandle = 0xffffffffUL;
    static constexpr bool validAmeHandle(ULONG h) noexcept { return (h & 0x80000000UL) == 0; }
    ULONG ameVideo{invalidAmeHandle}, ameAudio{invalidAmeHandle};
    int64_t ameAudioOffset{};
    std::jthread ameMonitor;
    static BOOL WINAPI ameVideoThunk(double t,BYTE* data,ULONG n,BOOL,void* ctx) {
        if (!std::isfinite(t)||t<0||t>1e10) return TRUE;
        videoThunk(nullptr,t,data,n,ctx);
        return TRUE;
    }
    static BOOL WINAPI ameAudioThunk(double t,BYTE* data,ULONG n,BOOL,void* ctx) {
        auto& p=*static_cast<Impl*>(ctx);
        if (std::isfinite(t)&&t>=0&&t<1e10) audioThunk(nullptr,t+p.ameAudioOffset/1e7,data,n,ctx);
        return TRUE;
    }
    bool configureAme(const Target& target,bool audioEnabled) {
        auto& a=ameApi();
        const auto fail=[&](const wchar_t* msg){error=msg;setLastError(error);return false;};
        if(!a.ready) return fail(L"AMESDK 运行库或必要接口不可用");
        auto name=ansi(target.name);
        auto open=[&](std::string name,AmeBuffer cb){
            ULONG h=a.create(name.data(),target.index,0,nullptr,cb,this,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr);
            return h;
        };
        ameVideo=open(name,ameVideoThunk);
        if (!validAmeHandle(ameVideo)) return fail(L"AMESDK 无法打开视频设备，请检查设备占用");
        AmeSignal input;
        if (!readAmeSignal(ameVideo,input)) return fail(L"AMESDK 正在等待有效逐行 HDMI 输入");
        ULONG color{},w{},h{},bits{}; double fps{};
        auto negotiate=[&](double rate){
            return a.setVideo(ameVideo,kFourccYuy2,input.w,input.h,16,rate)&&
                   a.getVideo(ameVideo,&color,&w,&h,&bits,&fps)&&color==kFourccYuy2&&
                   w==input.w&&h==input.h&&bits==16&&sameRateFamily(fps,input.fps);
        };
        if (!negotiate(input.fps)&&!negotiate(std::round(input.fps))) return fail(L"AMESDK 未能协商与 HDMI 匹配的 YUY2 输出");
        if (audioEnabled) {
            ameAudio=open(name+", Analog WaveIn",ameAudioThunk);
            ULONG ch{},b{},hz{};
            if(!validAmeHandle(ameAudio)||!a.setAudio||!a.getAudio||!a.setAudio(ameAudio,2,16,48000)||
               !a.getAudio(ameAudio,&ch,&b,&hz)||ch!=2||b!=16||hz!=48000)
                return fail(L"AMESDK 无法打开立体声 PCM，可在采集面板选择独立音频输入或不采集音频");
            audio={ch,b,hz};
        }
        width=w;height=h;stride=w*2;bytes=size_t(stride)*h;duration100ns=frameDuration(input.fps);
        configured=true;key=L"ame:auto";setLastError({});
        return true;
    }
    void watchAme(std::stop_token stop) {
        // A stop request should not wait out a 150 ms signal polling interval.
        std::condition_variable_any delay;
        std::mutex delayMutex;
        std::unique_lock waitLock(delayMutex);
        unsigned misses=0;
        while(!stop.stop_requested()) {
            delay.wait_for(waitLock,stop,std::chrono::milliseconds(150),[]{return false;});
            if(stop.stop_requested())return;
            AmeSignal s;
            if(readAmeSignal(ameVideo,s)&&s.w==width&&s.h==height&&sameRateFamily(s.fps,1e7/duration100ns)){misses=0;continue;}
            if(++misses<2)continue;
            std::lock_guard lock(mutex);reopen=true;error=L"AMESDK 输入信号变化，正在重新协商";return;
        }
    }
