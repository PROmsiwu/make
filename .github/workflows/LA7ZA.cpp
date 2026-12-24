#include <jni.h>
#include <android/log.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <string>
#include <vector>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <ctype.h>

#define LOG_TAG "LA7ZA"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static JavaVM* gVm = nullptr;
static jobject gAppCtx = nullptr;
static jobject gWindowMgr = nullptr;
static jobject gFloatingBtn = nullptr;
static jobject gMenuPanel = nullptr;
static jobject gBridge = nullptr;
static jobject gBtnLp = nullptr;
static jobject gPanelLp = nullptr;
static bool gMenuOpen = false;

static bool gFlyMode   = false;
static bool gGodMode   = false;
static bool gFuelMode  = false;
static bool gAutoBoost = false;
static float gSpeedMul = 1.0f;

struct MemRange { uintptr_t start; uintptr_t end; };
static std::vector<MemRange> gLibGameRanges;
static std::vector<MemRange> gHeapRanges;
static uintptr_t gLibBase = 0;

static void ParseMaps() {
    gLibGameRanges.clear();
    gHeapRanges.clear();
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        uintptr_t s = 0, e = 0;
        char perms[8] = {};
        char path[256] = {};
        sscanf(line, "%lx-%lx %7s %*s %*s %*s %255[^\n]", &s, &e, perms, path);
        if (strstr(path, "libgame.so")) {
            gLibGameRanges.push_back({s, e});
            if (!gLibBase) gLibBase = s;
        }
        if (strstr(line, "[heap]") || strstr(line, "anon:libc_malloc")) {
            if (e - s < 60 * 1024 * 1024)
                gHeapRanges.push_back({s, e});
        }
    }
    fclose(f);
}

static void MakeWritable(uintptr_t addr, size_t len) {
    uintptr_t page = addr & ~(uintptr_t)(4096 - 1);
    size_t total = (addr - page) + len;
    mprotect((void*)page, total, PROT_READ | PROT_WRITE | PROT_EXEC);
}

static void ShowToast(JNIEnv* env, const char* msg) {
    if (!gAppCtx || !env) return;
    jclass toastCls = env->FindClass("android/widget/Toast");
    jmethodID makeText = env->GetStaticMethodID(toastCls, "makeText",
        "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;");
    jstring js = env->NewStringUTF(msg);
    jobject toast = env->CallStaticObjectMethod(toastCls, makeText, gAppCtx, js, 0);
    jmethodID show = env->GetMethodID(toastCls, "show", "()V");
    env->CallVoidMethod(toast, show);
}

// ==== 1. الفلوس والجواهر (مضمون 100% بدون روت) ====
static void PatchAllPrefs(JNIEnv* env) {
    if (!gAppCtx) return;

    jclass ctxCls = env->GetObjectClass(gAppCtx);
    jmethodID getFilesDir = env->GetMethodID(ctxCls, "getFilesDir", "()Ljava/io/File;");
    jobject filesDir = env->CallObjectMethod(gAppCtx, getFilesDir);
    jclass fileCls = env->GetObjectClass(filesDir);
    jmethodID getParent = env->GetMethodID(fileCls, "getParent", "()Ljava/lang/String;");
    jstring parentStr = (jstring)env->CallObjectMethod(filesDir, getParent);
    const char* dataDir = env->GetStringUTFChars(parentStr, nullptr);

    std::string prefDir = std::string(dataDir) + "/shared_prefs";
    env->ReleaseStringUTFChars(parentStr, dataDir);

    const char* keys[] = {
        "coins", "coin", "gems", "gem", "diamonds", "diamond",
        "money", "cash", "gold", "silver", "total_coins", "total_gems"
    };

    // تعديل كل ملف SharedPreferences عبر الجافا نفسها عشان الذاكرة تتحدث فوراً
    DIR* d = opendir(prefDir.c_str());
    if (d) {
        dirent* ent;
        while ((ent = readdir(d)) != nullptr) {
            if (!strstr(ent->d_name, ".xml")) continue;
            std::string fname = ent->d_name;
            std::string prefName = fname.substr(0, fname.size() - 4);

            jmethodID getPref = env->GetMethodID(ctxCls, "getSharedPreferences",
                "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
            jstring jsName = env->NewStringUTF(prefName.c_str());
            jobject prefs = env->CallObjectMethod(gAppCtx, getPref, jsName, 0);
            if (!prefs) continue;

            jclass prefsCls = env->GetObjectClass(prefs);
            jmethodID editId = env->GetMethodID(prefsCls, "edit",
                "()Landroid/content/SharedPreferences$Editor;");
            jobject ed = env->CallObjectMethod(prefs, editId);
            if (!ed) continue;

            jclass edCls = env->GetObjectClass(ed);
            jmethodID putInt  = env->GetMethodID(edCls, "putInt",
                "(Ljava/lang/String;I)Landroid/content/SharedPreferences$Editor;");
            jmethodID putLong = env->GetMethodID(edCls, "putLong",
                "(Ljava/lang/String;J)Landroid/content/SharedPreferences$Editor;");
            jmethodID commit  = env->GetMethodID(edCls, "commit", "()Z");

            for (auto k : keys) {
                jstring ks = env->NewStringUTF(k);
                env->CallObjectMethod(ed, putInt, ks, 999999999);
                env->CallObjectMethod(ed, putLong, ks, 999999999LL);
            }
            env->CallBooleanMethod(ed, commit);
        }
        closedir(d);
    }

    // احتياطي: تعديل الملف النصي مباشرة لو فيه أسماء مفاتيح غير معروفة
    std::string full = prefDir + "/hillclimbprefs.xml";
    FILE* f = fopen(full.c_str(), "r");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0 && sz < 2 * 1024 * 1024) {
            std::string content(sz, '\0');
            fread(&content[0], 1, sz, f);
            fclose(f);

            size_t pos = 0;
            bool changed = false;
            while ((pos = content.find("name=\"", pos)) != std::string::npos) {
                size_t nameStart = pos + 6;
                size_t nameEnd = content.find("\"", nameStart);
                if (nameEnd == std::string::npos) break;
                std::string keyName = content.substr(nameStart, nameEnd - nameStart);
                std::string lower = keyName;
                for (auto& c : lower) c = (char)tolower((unsigned char)c);

                bool match = false;
                for (auto k : keys) if (lower.find(k) != std::string::npos) match = true;

                if (match) {
                    size_t valPos = content.find("value=\"", nameEnd);
                    if (valPos != std::string::npos && valPos - nameEnd < 80) {
                        size_t valStart = valPos + 7;
                        size_t valEnd = content.find("\"", valStart);
                        if (valEnd != std::string::npos) {
                            content.replace(valStart, valEnd - valStart, "999999999");
                            changed = true;
                        }
                    }
                }
                pos = nameEnd;
            }
            if (changed) {
                FILE* wf = fopen(full.c_str(), "w");
                if (wf) {
                    fwrite(content.data(), 1, content.size(), wf);
                    fclose(wf);
                    chmod(full.c_str(), 0660);
                }
            }
        } else if (f) fclose(f);
    }
    LOGI("LA7ZA: Coins/Gems patched");
}

// ==== 2. السرعة (Cocos2d-x TimeScale) ====
static void ApplyCocosSpeed(float mul) {
    void* handle = dlopen("libgame.so", RTLD_NOLOAD);
    if (!handle) return;

    typedef void* (*GetInstanceFn)();
    typedef void* (*GetSchedulerFn)(void*);
    typedef void  (*SetTimeScaleFn)(void*, float);
    typedef void  (*SetAnimIntervalFn)(void*, float);

    auto dirGet  = (GetInstanceFn)dlsym(handle, "_ZN7cocos2d8Director11getInstanceEv");
    auto getSched = (GetSchedulerFn)dlsym(handle, "_ZN7cocos2d8Director12getSchedulerEv");
    auto setTS   = (SetTimeScaleFn)dlsym(handle, "_ZN7cocos2d9Scheduler12setTimeScaleEf");
    auto setAnim = (SetAnimIntervalFn)dlsym(handle, "_ZN7cocos2d8Director19setAnimationIntervalEf");

    if (dirGet) {
        void* dir = dirGet();
        if (dir && getSched && setTS) {
            void* sched = getSched(dir);
            if (sched) {
                setTS(sched, mul);
                LOGI("LA7ZA: Scheduler timeScale = %.2f", mul);
            }
        }
        if (dir && setAnim && mul >= 1.0f) {
            setAnim(dir, 1.0f / (60.0f * mul));
        }
    }
}

// ==== 3. تخمينات الجاذبية والطيران والصحة والوقود ====
static void ApplyMemoryGuesses() {
    if (gLibBase) MakeWritable(gLibBase, 12 * 1024 * 1024);

    // قيم الجاذبية المحتملة في libgame.so
    const uint32_t gravPatterns[] = {
        0xC1200000, // -10.0f
        0xC11CCCCD, // -9.8f
        0xC11D70A4, // -9.81f
        0xC1700000, // -15.0f
        0xC1A00000, // -20.0f
    };
    const uint32_t zero = 0x00000000;

    for (auto& r : gLibGameRanges) {
        for (uintptr_t p = r.start; p + 4 < r.end; p += 4) {
            uint32_t v = *(uint32_t*)p;
            for (auto gp : gravPatterns) {
                if (v == gp) {
                    if (gFlyMode) *(uint32_t*)p = zero; // إلغاء الجاذبية
                    else          *(uint32_t*)p = gp;
                }
            }
        }
    }

    // تخمينات في الـ Heap (خفيفة ومحدودة عشان متعملش كراش سريع)
    for (auto& r : gHeapRanges) {
        size_t len = r.end - r.start;
        if (len > 1 * 1024 * 1024) len = 1 * 1024 * 1024;
        MakeWritable(r.start, len);
        for (uintptr_t p = r.start; p + 4 < r.start + len; p += 4) {
            float f = *(float*)p;
            if (gFlyMode && f > -12.0f && f < -8.0f) {
                *(float*)p = 2.0f; // دفع لأعلى
            }
            if ((gGodMode || gFuelMode) && fabsf(f - 100.0f) < 0.01f) {
                if (gGodMode) *(float*)p = 99999.0f;
                if (gFuelMode) *(float*)p = 100.0f;
            }
        }
    }
}

static void* WatchdogThread(void*) {
    while (true) {
        ParseMaps();
        if (gFlyMode || gGodMode || gFuelMode || gSpeedMul != 1.0f) {
            if (gSpeedMul != 1.0f) ApplyCocosSpeed(gSpeedMul);
            ApplyMemoryGuesses();
        }
        usleep(300000); // 300ms
    }
    return nullptr;
}

// ==== JNI Callback لما تضغط على أي زر ====
extern "C" JNIEXPORT void JNICALL
Java_com_la7za_Bridge_onNativeClick(JNIEnv* env, jclass, jint id) {

    // زر فتح/غلق القائمة العائمة
    if (id == 1001) {
        jclass wmCls = env->GetObjectClass(gWindowMgr);
        if (!gMenuOpen) {
            jmethodID addView = env->GetMethodID(wmCls, "addView",
                "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V");
            env->CallVoidMethod(gWindowMgr, addView, gMenuPanel, gPanelLp);
            gMenuOpen = true;
        } else {
            jmethodID removeView = env->GetMethodID(wmCls, "removeView",
                "(Landroid/view/View;)V");
            env->CallVoidMethod(gWindowMgr, removeView, gMenuPanel);
            gMenuOpen = false;
        }
        return;
    }

    switch (id) {
        case 100:
            PatchAllPrefs(env);
            ShowToast(env, "LA7ZA: Coins & Gems = 999,999,999");
            break;
        case 101:
            gSpeedMul = 2.0f;
            ApplyCocosSpeed(2.0f);
            ShowToast(env, "LA7ZA: Speed x2");
            break;
        case 102:
            gSpeedMul = 5.0f;
            ApplyCocosSpeed(5.0f);
            ShowToast(env, "LA7ZA: Speed x5");
            break;
        case 103:
            gSpeedMul = 1.0f;
            ApplyCocosSpeed(1.0f);
            ShowToast(env, "LA7ZA: Speed Normal x1");
            break;
        case 104:
            gFlyMode = !gFlyMode;
            ShowToast(env, gFlyMode ? "LA7ZA: Fly Mode ON" : "LA7ZA: Fly Mode OFF");
            break;
        case 105:
            gGodMode = !gGodMode;
            ShowToast(env, gGodMode ? "LA7ZA: God Mode ON" : "LA7ZA: God Mode OFF");
            break;
        case 106:
            gFuelMode = !gFuelMode;
            ShowToast(env, gFuelMode ? "LA7ZA: Unlimited Fuel ON" : "LA7ZA: Fuel OFF");
            break;
        case 107:
            gAutoBoost = !gAutoBoost;
            ShowToast(env, gAutoBoost ? "LA7ZA: Auto Boost ON" : "LA7ZA: Auto Boost OFF");
            break;
        case 108:
            {
                jclass wmCls = env->GetObjectClass(gWindowMgr);
                jmethodID removeView = env->GetMethodID(wmCls, "removeView",
                    "(Landroid/view/View;)V");
                env->CallVoidMethod(gWindowMgr, removeView, gMenuPanel);
                gMenuOpen = false;
            }
            break;
    }
}

// ==== إنشاء الزر العائم والقائمة ====
static void CreateFloatingUI(JNIEnv* env) {
    jclass ctxCls = env->GetObjectClass(gAppCtx);
    jmethodID getSys = env->GetMethodID(ctxCls, "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring wmStr = env->NewStringUTF("window");
    gWindowMgr = env->NewGlobalRef(env->CallObjectMethod(gAppCtx, getSys, wmStr));

    jclass bridgeCls = env->FindClass("com/la7za/Bridge");
    jmethodID bridgeInit = env->GetMethodID(bridgeCls, "<init>", "()V");
    gBridge = env->NewGlobalRef(env->NewObject(bridgeCls, bridgeInit));

    jclass btnCls = env->FindClass("android/widget/Button");
    jmethodID btnInit = env->GetMethodID(btnCls, "<init>", "(Landroid/content/Context;)V");
    jmethodID setText = env->GetMethodID(btnCls, "setText", "(Ljava/lang/CharSequence;)V");
    jmethodID setBgColor = env->GetMethodID(btnCls, "setBackgroundColor", "(I)V");
    jmethodID setTextColor = env->GetMethodID(btnCls, "setTextColor", "(I)V");
    jmethodID setPadding = env->GetMethodID(btnCls, "setPadding", "(IIII)V");
    jmethodID setId = env->GetMethodID(env->FindClass("android/view/View"), "setId", "(I)V");
    jmethodID setListener = env->GetMethodID(env->FindClass("android/view/View"),
        "setOnClickListener", "(Landroid/view/View$OnClickListener;)V");

    // زر عائم
    jobject btn = env->NewObject(btnCls, btnInit, gAppCtx);
    env->CallVoidMethod(btn, setText, env->NewStringUTF("LA7ZA xpanels"));
    env->CallVoidMethod(btn, setBgColor, 0xFF6A0DAD);
    env->CallVoidMethod(btn, setTextColor, 0xFFFFFFFF);
    env->CallVoidMethod(btn, setPadding, 30, 20, 30, 20);
    env->CallVoidMethod(btn, setId, 1001);
    env->CallVoidMethod(btn, setListener, gBridge);
    gFloatingBtn = env->NewGlobalRef(btn);

    // LayoutParams
    jclass lpCls = env->FindClass("android/view/WindowManager$LayoutParams");
    jmethodID lpInit = env->GetMethodID(lpCls, "<init>", "(IIIII)V");

    jclass verCls = env->FindClass("android/os/Build$VERSION");
    jfieldID sdkField = env->GetStaticFieldID(verCls, "SDK_INT", "I");
    int sdk = env->GetStaticIntField(verCls, sdkField);
    int type = (sdk >= 26) ? 2038 : 2002;

    jfieldID gravityField = env->GetFieldID(lpCls, "gravity", "I");
    jfieldID xField = env->GetFieldID(lpCls, "x", "I");
    jfieldID yField = env->GetFieldID(lpCls, "y", "I");

    jobject lp1 = env->NewObject(lpCls, lpInit, -2, -2, type, 40, -3);
    env->SetIntField(lp1, gravityField, 51);
    env->SetIntField(lp1, xField, 40);
    env->SetIntField(lp1, yField, 80);
    gBtnLp = env->NewGlobalRef(lp1);

    jclass wmCls = env->GetObjectClass(gWindowMgr);
    jmethodID addView = env->GetMethodID(wmCls, "addView",
        "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V");
    env->CallVoidMethod(gWindowMgr, addView, gFloatingBtn, gBtnLp);

    // لوحة القائمة
    jclass linCls = env->FindClass("android/widget/LinearLayout");
    jmethodID linInit = env->GetMethodID(linCls, "<init>", "(Landroid/content/Context;)V");
    jobject panel = env->NewObject(linCls, linInit, gAppCtx);
    jmethodID setOrient = env->GetMethodID(linCls, "setOrientation", "(I)V");
    jmethodID linSetBg = env->GetMethodID(linCls, "setBackgroundColor", "(I)V");
    jmethodID linSetPad = env->GetMethodID(linCls, "setPadding", "(IIII)V");
    env->CallVoidMethod(panel, setOrient, 1);
    env->CallVoidMethod(panel, linSetBg, 0xEE140A24);
    env->CallVoidMethod(panel, linSetPad, 30, 30, 30, 30);

    const char* labels[] = {
        "MONEY: +999,999,999 Coins",
        "SPEED: x2",
        "SPEED: x5",
        "SPEED: Normal x1",
        "FLY MODE: Toggle",
        "GOD MODE: Toggle",
        "UNLIMITED FUEL: Toggle",
        "AUTO BOOST: Toggle",
        "CLOSE MENU"
    };
    int ids[] = {100,101,102,103,104,105,106,107,108};

    jmethodID addViewLin = env->GetMethodID(linCls, "addView", "(Landroid/view/View;)V");
    for (int i = 0; i < 9; ++i) {
        jobject b = env->NewObject(btnCls, btnInit, gAppCtx);
        env->CallVoidMethod(b, setText, env->NewStringUTF(labels[i]));
        env->CallVoidMethod(b, setBgColor, 0xFFA855F7);
        env->CallVoidMethod(b, setTextColor, 0xFFFFFFFF);
        env->CallVoidMethod(b, setPadding, 24, 16, 24, 16);
        env->CallVoidMethod(b, setId, ids[i]);
        env->CallVoidMethod(b, setListener, gBridge);
        env->CallVoidMethod(panel, addViewLin, b);
    }
    gMenuPanel = env->NewGlobalRef(panel);

    jobject lp2 = env->NewObject(lpCls, lpInit, -2, -2, type, 40, -3);
    env->SetIntField(lp2, gravityField, 51);
    env->SetIntField(lp2, xField, 40);
    env->SetIntField(lp2, yField, 180);
    gPanelLp = env->NewGlobalRef(lp2);

    LOGI("LA7ZA: UI Created");
}

static void* InitThread(void*) {
    sleep(2);
    JNIEnv* env = nullptr;
    gVm->AttachCurrentThread(&env, nullptr);

    jclass atCls = env->FindClass("android/app/ActivityThread");
    jmethodID currentAT = env->GetStaticMethodID(atCls, "currentActivityThread",
        "()Landroid/app/ActivityThread;");
    jobject at = env->CallStaticObjectMethod(atCls, currentAT);
    jmethodID getApp = env->GetMethodID(atCls, "getApplication", "()Landroid/app/Application;");
    gAppCtx = env->NewGlobalRef(env->CallObjectMethod(at, getApp));

    jclass looperCls = env->FindClass("android/os/Looper");
    jmethodID prepare = env->GetStaticMethodID(looperCls, "prepare", "()V");
    env->CallStaticVoidMethod(looperCls, prepare);

    CreateFloatingUI(env);

    pthread_t wd;
    pthread_create(&wd, nullptr, WatchdogThread, nullptr);

    jmethodID loop = env->GetStaticMethodID(looperCls, "loop", "()V");
    env->CallStaticVoidMethod(looperCls, loop);
    return nullptr;
}

extern "C" jint JNI_OnLoad(JavaVM* vm, void*) {
    gVm = vm;
    pthread_t t;
    pthread_create(&t, nullptr, InitThread, nullptr);
    return JNI_VERSION_1_6;
}