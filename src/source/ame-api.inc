// AMESDK.H (Windows x64): handles are ULONG and success is BOOL.
// Video and analog WaveIn are distinct device handles.
using AmeBuffer = BOOL (WINAPI *)(double, BYTE*, ULONG, BOOL, void*);
struct AmeApi {
    using Create = ULONG (WINAPI *)(char*, UINT, ULONG, HWND, AmeBuffer, void*, HWND, AmeBuffer, void*,
                                    HWND, AmeBuffer, void*, HWND, AmeBuffer, void*);
    Create create{};
    BOOL (WINAPI *run)(ULONG){}, (WINAPI *stop)(ULONG){}, (WINAPI *destroy)(ULONG){};
    BOOL (WINAPI *prop)(ULONG, ULONG, ULONG*){};
    BOOL (WINAPI *setVideo)(ULONG, ULONG, ULONG, ULONG, ULONG, double){};
    BOOL (WINAPI *getVideo)(ULONG, ULONG*, ULONG*, ULONG*, ULONG*, double*){};
    BOOL (WINAPI *getAudio)(ULONG, ULONG*, ULONG*, ULONG*){};
    BOOL (WINAPI *setAudio)(ULONG, ULONG, ULONG, ULONG){};
    bool ready{};
};
AmeApi& ameApi() {
    static AmeApi abi=[] {
        AmeApi a;
        const auto file=programDirectory()/L"runtime"/L"qcap"/L"AMESDK.X64.DLL";
        auto dll=LoadLibraryExW(file.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!dll) return a;
        auto bind=[&](auto& slot,const char* name) {
            slot=reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(dll,name));
        };
        bind(a.create,"AMESDK_CREATE"); bind(a.run,"AMESDK_RUN"); bind(a.stop,"AMESDK_STOP");
        bind(a.destroy,"AMESDK_DESTROY"); bind(a.prop,"AMESDK_GET_CUSTOM_PROPERTY");
        bind(a.setVideo,"?AMESDK_SET_FORMAT@@YAHKKKKKN@Z"); bind(a.getVideo,"?AMESDK_GET_FORMAT@@YAHKPEAK000PEAN@Z");
        bind(a.setAudio,"?AMESDK_SET_FORMAT@@YAHKKKK@Z"); bind(a.getAudio,"?AMESDK_GET_FORMAT@@YAHKPEAK00@Z");
        a.ready=a.create&&a.run&&a.stop&&a.destroy&&a.prop&&a.setVideo&&a.getVideo;
        return a;
    }();
    return abi;
}
struct AmeSignal { ULONG w{},h{}; double fps{}; };
bool readAmeSignal(ULONG handle,AmeSignal& signal) {
    auto prop=ameApi().prop;
    ULONG lock{},size{},scan{},rate{},fraction{};
    // YUAN Device Custom Property Table, group G02: native HDMI timing (not grab FPS).
    if (!prop(handle,230,&lock)||lock!=1||!prop(handle,210,&size)||!prop(handle,223,&scan)||
        scan!=0||!prop(handle,208,&rate)||!rate||rate>240) return false;
    prop(handle,241,&fraction);
    signal={size>>16,size&65535,rate*(fraction==1 ? 1000.0/1001.0 : 1.0)};
    return signal.w>=2&&!(signal.w%2)&&signal.w<=3840&&signal.h&&signal.h<=2160;
}
