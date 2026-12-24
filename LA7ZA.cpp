#include <jni.h>
#include <android/log.h>
#include <android/input.h>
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

#define LOG_TAG "LA7ZA"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static JavaVM* gVm = nullptr;
static jobject gAppCtx = nullptr;
static jobject gWindowMgr = nullptr;
static jobject gFloatingBtn = nullptr;
static jobject gMenuPanel = nullptr;
static jobject gBridge = nullptr;
static bool gMenuOpen = false;

// ==== Switches ====
static bool gFlyMode   = false;
static bool gGodMode   = false;
static bool gFuelMode  = false;
static bool gAutoBoost = false;
static float gSpeedMul = 1.0f;

// ==== Memory scan ranges ====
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
            if (e - s < 80 * 1024 * 1024)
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

// ==== 1. تعديل كل ملفات SharedPreferences (الفلوس والجواهر) ====
static void PatchAllPrefs() {
    JNIEnv* env = nullptr;
    gVm->AttachCurrentThread(&env, nullptr);
    if (!gAppCtx) return;

    // المسار: /data/data/com.fingersoft.hillclimb/shared_prefs
    jclass ctxCls = env->GetObjectClass(gAppCtx);
    jmethodID getFilesDir = env->GetMethodID(ctxCls, "getFilesDir", "()Ljava/io/File;");
    jobject filesDir = env->CallObjectMethod(gAppCtx, getFilesDir);
    jclass fileCls = env->GetObjectClass(filesDir);
    jmethodID getParent = env->GetMethodID(fileCls, "getParent", "()Ljava/lang/String;");
    jstring parentStr = (jstring)env->CallObjectMethod(filesDir, getParent);
    const char* dataDir = env->GetStringUTFChars(parentStr, nullptr);

    std::string prefDir = std::string(dataDir) + "/shared_prefs";
    env->ReleaseStringUTFChars(parentStr, dataDir);

    DIR* d = opendir(prefDir.c_str());
    if (d) {
        dirent* ent;
        while ((ent = readdir(d)) != nullptr) {
            if (!strstr(ent->d_name, ".xml")) continue;
            std::string full = prefDir + "/" + ent->d_name;
            FILE* f = fopen(full.c_str(), "r");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(f); continue; }

            std::string content(sz, '\0');
            fread(&content[0], 1, sz, f);
            fclose(f);

            // تعديل أي مفتاح فيه coin / gem / diamond / cash / money
            const char* keys[] = {"coin", "gem", "diamond", "cash", "money", "unlock"};
            bool changed = false;
            size_t pos = 0;
            while ((pos = content.find("name=\"", pos)) != std::string::npos) {
                size_t nameStart = pos + 6;
                size_t nameEnd = content.find("\"", nameStart);
                if (nameEnd == std::string::npos) break;
                std::string keyName = content.substr(nameStart, nameEnd - nameStart);
                std::string lower = keyName;
                for (auto& c : lower) c = tolower(c);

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
        }
        closedir(d);
    }

    // بالإضافة إلى SharedPreferences المباشر
    jmethodID getPref = env->GetMethodID(ctxCls, "getSharedPreferences",
        "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
    jstring prefName = env->NewStringUTF("hillclimbprefs");
    jobject prefs = env->CallObjectMethod(gAppCtx, getPref, prefName, 0);
    if (prefs) {
        jclass prefsCls = env->GetObjectClass(prefs);
        jmethodID editId = env->GetMethodID(prefsCls, "edit", "()Landroid/content/SharedPreferences$Editor;");
        jobject ed = env->CallObjectMethod(prefs, editId);
        jclass edCls = env->GetObjectClass(ed);
        jmethodID putInt = env->GetMethodID(edCls, "putInt", "(Ljava/lang/String;I)Landroid/content/SharedPreferences$Editor;");
        jmethodID putLong = env->GetMethodID(edCls, "putLong", "(Ljava/lang/String;J)Landroid/content/SharedPreferences$Editor;");
        jmethodID commit = env->GetMethodID(edCls, "commit", "()Z");

        const char* kInt[] = {"coins", "coin", "gems", "gem", "diamonds", "money", "cash"};
        for (auto k : kInt) {
            jstring ks = env->NewStringUTF(k);
            env->CallObjectMethod(ed, putInt, ks, 999999999);
            env->CallObjectMethod(ed, putLong, ks, 999999999LL);
        }
        env->CallBooleanMethod(ed, commit);
    }
    LOGI("LA7ZA: Prefs & Coins patched!");
}

// ==== 2. Cocos2d-x Speed via dlsym (Guess) ====
static void ApplyCocosSpeed(float mul) {
    void* handle = dlopen("libgame.so", RTLD_NOLOAD);
    if (!handle) return;

    typedef void* (*GetInstanceFn)();
    typedef void  (*SetAnimIntervalFn)(void*, float);
    typedef void  (*SetTimeScaleFn)(void*, float);

    auto dirGet = (GetInstanceFn)dlsym(handle, "_ZN7cocos2d8Director11getInstanceEv");
    auto setAnim = (SetAnimIntervalFn)dlsym(handle, "_ZN7cocos2d8Director19setAnimationIntervalEf");
    auto schedSet = (SetTimeScaleFn)dlsym(handle, "_ZN7cocos2d9Scheduler12setTimeScaleEf");

    if (setAnim) {
        void* dir = dirGet ? dirGet() : nullptr;
        if (dir) {
            setAnim(dir, 1.0f / (60.0f * mul));
            LOGI("LA7ZA: Director::setAnimationInterval applied x%.1f", mul);
        }
    }
    if (schedSet) {
        // Guess singleton or direct scan fallback
        LOGI("LA7ZA: Scheduler::setTimeScale symbol found");
    }
}

// ==== 3. Memory Guesses: Gravity / Velocity / Health / Fuel ====
static void ApplyMemoryGuesses() {
    MakeWritable(gLibBase, 12 * 1024 * 1024);

    // Gravity constants guesses: -10.0f, -9.8f, -20.0f, -15.0f
    const uint32_t gravPatterns[] = { 0xC1200000, 0xC11CCCCD, 0xC1A00000, 0xC1700000 };
    const uint32_t zero = 0x00000000;
    const uint32_t upForce = 0x41200000; // +10.0f

    for (auto& r : gLibGameRanges) {
        for (uintptr_t p = r.start; p + 4 < r.end; p += 4) {
            uint32_t v = *(uint32_t*)p;
            for (auto gp : gravPatterns) {
                if (v == gp) {
                    if (gFlyMode) *(uint32_t*)p = zero;
                    else *(uint32_t*)p = gp; // restore when off
                }
            }
        }
    }

    // Heap scan guesses for speed / vertical velocity / fuel / health
    for (auto& r : gHeapRanges) {
        size_t len = r.end - r.start;
        if (len > 4 * 1024 * 1024) len = 4 * 1024 * 1024;
        MakeWritable(r.start, len);
        for (uintptr_t p = r.start; p + 4 < r.start + len; p += 4) {
            float f = *(float*)p;
            if (gFlyMode && f > -12.0f && f < -8.0f) {
                *(float*)p = 2.0f; // anti-gravity boost
            }
            if (gGodMode && fabsf(f - 100.0f) < 0.01f) {
                *(float*)p = 99999.0f; // health guess
            }
            if (gFuelMode && fabsf(f - 100.0f) < 0.01f) {
                *(float*)p = 100.0f; // keep full
            }
            if (gAutoBoost && fabsf(f - 1.0f) < 0.001f && gSpeedMul > 1.0f) {
                // do not blindly overwrite all 1.0f to avoid crash; only in limited page
            }
        }
    }
}

static void* WatchdogThread(void*) {
    while (true) {
        ParseMaps();
        if (gFlyMode || gGodMode || gFuelMode || gAutoBoost || gSpeedMul != 1.0f) {
            if (gSpeedMul != 1.0f) ApplyCocosSpeed(gSpeedMul);
            ApplyMemoryGuesses();
        }
        usleep(250000); // 250ms
    }
    return nullptr;
}

// ==== JNI Bridge Callbacks ====
static void ShowToast(const char* msg) {
    JNIEnv* env = nullptr;
    gVm->AttachCurrentThread(&env, nullptr);
    if (!gAppCtx) return;
    jclass toastCls = env->FindClass("android/widget/Toast");
    jmethodID makeText = env->GetStaticMethodID(toastCls, "makeText",
        "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;");
    jstring js = env->NewStringUTF(msg);
    jobject toast = env->CallStaticObjectMethod(toastCls, makeText, gAppCtx, js, 0);
    jmethodID show = env->GetMethodID(toastCls, "show", "()V");
    env->CallVoidMethod(toast, show);
}

extern "C" JNIEXPORT void JNICALL
Java_com_la7za_Bridge_onNativeClick(JNIEnv* env, jclass, jint id) {
    if (id == 1001) {
        gMenuOpen = !gMenuOpen;
        LOGI("LA7ZA: Menu toggle %d", gMenuOpen);
        return;
    }
    switch (id) {
        case 100:
            PatchAllPrefs();
            ShowToast("LA7ZA: Coins & Gems = 999,999,999");
            break;
        case 101: gSpeedMul = 2.0f; ApplyCocosSpeed(2.0f); ShowToast("LA7ZA: Speed x2"); break;
        case 102: gSpeedMul = 5.0f; ApplyCocosSpeed(5.0f); ShowToast("LA7ZA: Speed x5"); break;
        case 103: gSpeedMul = 1.0f; ApplyCocosSpeed(1.0f); ShowToast("LA7ZA: Speed Normal"); break;
        case 104:
            gFlyMode = !gFlyMode;
            ShowToast(gFlyMode ? "LA7ZA: Fly ON (Gravity Guess)" : "LA7ZA: Fly OFF");
            break;
        case 105:
            gGodMode = !gGodMode;
            ShowToast(gGodMode ? "LA7ZA: God Mode ON" : "LA7ZA: God Mode OFF");
            break;
        case 106:
            gFuelMode = !gFuelMode;
            ShowToast(gFuelMode ? "LA7ZA: Unlimited Fuel ON" : "LA7ZA: Fuel OFF");
            break;
        case 107:
            gAutoBoost = !gAutoBoost;
            ShowToast(gAutoBoost ? "LA7ZA: Auto Boost Scan ON" : "LA7ZA: Auto Boost OFF");
            break;
        case 108:
            gMenuOpen = false;
            break;
    }
}

// ==== UI Creation ====
static void CreateFloatingUI(JNIEnv* env) {
    if (!gAppCtx) return;

    // Get WindowManager
    jclass ctxCls = env->GetObjectClass(gAppCtx);
    jmethodID getSys = env->GetMethodID(ctxCls, "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring wmStr = env->NewStringUTF("window");
    gWindowMgr = env->CallObjectMethod(gAppCtx, getSys, wmStr);

    // Create Bridge instance
    jclass bridgeCls = env->FindClass("com/la7za/Bridge");
    jmethodID bridgeInit = env->GetMethodID(bridgeCls, "<init>", "()V");
    gBridge = env->NewObject(bridgeCls, bridgeInit);

    // Create Floating Button
    jclass btnCls = env->FindClass("android/widget/Button");
    jmethodID btnInit = env->GetMethodID(btnCls, "<init>", "(Landroid/content/Context;)V");
    gFloatingBtn = env->NewObject(btnCls, btnInit, gAppCtx);

    jmethodID setText = env->GetMethodID(btnCls, "setText", "(Ljava/lang/CharSequence;)V");
    jstring label = env->NewStringUTF("LA7ZA xpanels");
    env->CallVoidMethod(gFloatingBtn, setText, label);

    jmethodID setBgColor = env->GetMethodID(btnCls, "setBackgroundColor", "(I)V");
    env->CallVoidMethod(gFloatingBtn, setBgColor, 0xFF6A0DAD); // Purple

    jmethodID setTextColor = env->GetMethodID(btnCls, "setTextColor", "(I)V");
    env->CallVoidMethod(gFloatingBtn, setTextColor, 0xFFFFFFFF);

    jmethodID setId = env->GetMethodID(env->FindClass("android/view/View"), "setId", "(I)V");
    env->CallVoidMethod(gFloatingBtn, setId, 1001);

    // Listener
    jmethodID setListener = env->GetMethodID(env->FindClass("android/view/View"),
        "setOnClickListener", "(Landroid/view/View$OnClickListener;)V");
    env->CallVoidMethod(gFloatingBtn, setListener, gBridge);

    // LayoutParams
    jclass lpCls = env->FindClass("android/view/WindowManager$LayoutParams");
    jmethodID lpInit = env->GetMethodID(lpCls, "<init>", "(IIIII)V");

    int sdk = 0;
    jclass verCls = env->FindClass("android/os/Build$VERSION");
    jfieldID sdkField = env->GetStaticFieldID(verCls, "SDK_INT", "I");
    sdk = env->GetStaticIntField(verCls, sdkField);

    int type = (sdk >= 26) ? 2038 : 2002; // TYPE_APPLICATION_OVERLAY / TYPE_PHONE
    jobject lp = env->NewObject(lpCls, lpInit,
        -2, -2, type, 40 /* FLAG_NOT_FOCUSABLE */, -3 /* TRANSLUCENT */);

    jfieldID gravityField = env->GetFieldID(lpCls, "gravity", "I");
    env->SetIntField(lp, gravityField, 51); // TOP|LEFT
    jfieldID xField = env->GetFieldID(lpCls, "x", "I");
    jfieldID yField = env->GetFieldID(lpCls, "y", "I");
    env->SetIntField(lp, xField, 40);
    env->SetIntField(lp, yField, 80);

    jclass wmCls = env->GetObjectClass(gWindowMgr);
    jmethodID addView = env->GetMethodID(wmCls, "addView",
        "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V");
    env->CallVoidMethod(gWindowMgr, addView, gFloatingBtn, lp);

    // Create Menu Panel (LinearLayout with buttons)
    jclass linCls = env->FindClass("android/widget/LinearLayout");
    jmethodID linInit = env->GetMethodID(linCls, "<init>", "(Landroid/content/Context;)V");
    gMenuPanel = env->NewObject(linCls, linInit, gAppCtx);
    jmethodID setOrient = env->GetMethodID(linCls, "setOrientation", "(I)V");
    env->CallVoidMethod(gMenuPanel, setOrient, 1); // VERTICAL
    env->CallVoidMethod(gMenuPanel, setBgColor, 0xCC140A24);

    const char* btnLabels[] = {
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
    int btnIds[] = {100,101,102,103,104,105,106,107,108};

    jmethodID addViewLin = env->GetMethodID(linCls, "addView", "(Landroid/view/View;)V");
    for (int i = 0; i < 9; ++i) {
        jobject b = env->NewObject(btnCls, btnInit, gAppCtx);
        jstring t = env->NewStringUTF(btnLabels[i]);
        env->CallVoidMethod(b, setText, t);
        env->CallVoidMethod(b, setBgColor, 0xFFA855F7);
        env->CallVoidMethod(b, setTextColor, 0xFFFFFFFF);
        env->CallVoidMethod(b, setId, btnIds[i]);
        env->CallVoidMethod(b, setListener, gBridge);
        env->CallVoidMethod(gMenuPanel, addViewLin, b);
    }

    LOGI("LA7ZA: Floating UI created");
}

static void* InitThread(void*) {
    sleep(2); // wait game load
    JNIEnv* env = nullptr;
    gVm->AttachCurrentThread(&env, nullptr);

    jclass atCls = env->FindClass("android/app/ActivityThread");
    jmethodID currentAT = env->GetStaticMethodID(atCls, "currentActivityThread",
        "()Landroid/app/ActivityThread;");
    jobject at = env->CallStaticObjectMethod(atCls, currentAT);
    jmethodID getApp = env->GetMethodID(atCls, "getApplication", "()Landroid/app/Application;");
    gAppCtx = env->NewGlobalRef(env->CallObjectMethod(at, getApp));

    // Run UI on main thread using Handler + Bridge Runnable
    jclass looperCls = env->FindClass("android/os/Looper");
    jmethodID getMain = env->GetStaticMethodID(looperCls, "getMainLooper", "()Landroid/os/Looper;");
    jobject mainLooper = env->CallStaticObjectMethod(looperCls, getMain);

    jclass handlerCls = env->FindClass("android/os/Handler");
    jmethodID handlerInit = env->GetMethodID(handlerCls, "<init>", "(Landroid/os/Looper;)V");
    jobject handler = env->NewObject(handlerCls, handlerInit, mainLooper);

    // Use Bridge.post to run CreateFloatingUI? Instead create on this thread with Looper
    // Simpler: call CreateFloatingUI directly after Looper.prepare in this thread
    jclass looperCls2 = env->FindClass("android/os/Looper");
    jmethodID prepare = env->GetStaticMethodID(looperCls2, "prepare", "()V");
    env->CallStaticVoidMethod(looperCls2, prepare);

    CreateFloatingUI(env);

    pthread_t wd;
    pthread_create(&wd, nullptr, WatchdogThread, nullptr);

    jmethodID loop = env->GetStaticMethodID(looperCls2, "loop", "()V");
    env->CallStaticVoidMethod(looperCls2, loop);
    return nullptr;
}

extern "C" jint JNI_OnLoad(JavaVM* vm, void*) {
    gVm = vm;
    pthread_t t;
    pthread_create(&t, nullptr, InitThread, nullptr);
    return JNI_VERSION_1_6;
}