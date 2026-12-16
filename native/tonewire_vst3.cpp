// SPDX-License-Identifier: MIT
/*
 * tonewire_vst3 — hosting VST3 plugins as inserts and instruments.
 *
 * VST3 second, and CLAP first, for reasons this file demonstrates: where CLAP is plain C
 * structs and function pointers, VST3 is COM — reference counting, `queryInterface`, a
 * host context the plugin interrogates, and a bundle layout to walk. The result is the
 * same `tonewire_effect` either way, so nothing above this line can tell which it is
 * holding. That was the point of the vtable.
 *
 * Only `vst3_pluginterfaces` is vendored — 640 KB of headers, MIT since 2025 — not the
 * full SDK. Everything the SDK's helper classes would do is done explicitly here, which
 * is more code but no dependency and no build system to adopt.
 *
 * Not yet: parameter *naming*. Parameters are addressed by their VST3 id, which is what
 * the audio side needs; presenting them by name is more IEditController work.
 */

#include "tonewire_vst3.h"

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"

#include "tonewire_platform_window.h"

#include <CoreFoundation/CoreFoundation.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr int kMaxEvents = 256;

/* ------------------------------------------------------------------ */
/* Host side of the COM contract                                       */
/* ------------------------------------------------------------------ */

/*
 * The host object a plugin is handed at initialise time.
 *
 * Plugins ask it for interfaces and many refuse to load without an IHostApplication, so
 * this is not optional politeness. It is deliberately single-instance and never actually
 * freed: it outlives every plugin, so reference counting it would be ceremony.
 */
class HostApplication : public IHostApplication {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override {
        if (FUnknownPrivate::iidEqual(iid, IHostApplication::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IHostApplication *>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    tresult PLUGIN_API getName(String128 name) override {
        static const char16_t kName[] = u"Tonewire";
        memcpy(name, kName, sizeof(kName));
        return kResultOk;
    }

    tresult PLUGIN_API createInstance(TUID, TUID, void **obj) override {
        /* Message and attribute-list creation, which only matter for plugins that talk
         * between their processor and controller halves. Nothing here does. */
        *obj = nullptr;
        return kResultFalse;
    }
};

HostApplication gHost;

/* A parameter change queue holding one value, which is all a host needs to set one. */
class ParamQueue : public IParamValueQueue {
public:
    ParamID id = 0;
    ParamValue value = 0.0;

    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override {
        if (FUnknownPrivate::iidEqual(iid, IParamValueQueue::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return 1; }

    tresult PLUGIN_API getPoint(int32 index, int32 &sampleOffset, ParamValue &out) override {
        if (index != 0) return kResultFalse;
        sampleOffset = 0;
        out = value;
        return kResultOk;
    }

    tresult PLUGIN_API addPoint(int32, ParamValue, int32 &) override { return kResultFalse; }
};

/* The set of parameter changes for one block. */
class ParamChanges : public IParameterChanges {
public:
    std::vector<ParamQueue> queues;

    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override {
        if (FUnknownPrivate::iidEqual(iid, IParameterChanges::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    int32 PLUGIN_API getParameterCount() override { return static_cast<int32>(queues.size()); }

    IParamValueQueue *PLUGIN_API getParameterData(int32 index) override {
        if (index < 0 || index >= static_cast<int32>(queues.size())) return nullptr;
        return &queues[static_cast<size_t>(index)];
    }

    IParamValueQueue *PLUGIN_API addParameterData(const ParamID &, int32 &) override {
        return nullptr;
    }
};

/* Notes for one block. */
class EventList : public IEventList {
public:
    std::vector<Event> events;

    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override {
        if (FUnknownPrivate::iidEqual(iid, IEventList::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    int32 PLUGIN_API getEventCount() override { return static_cast<int32>(events.size()); }

    tresult PLUGIN_API getEvent(int32 index, Event &out) override {
        if (index < 0 || index >= static_cast<int32>(events.size())) return kResultFalse;
        out = events[static_cast<size_t>(index)];
        return kResultOk;
    }

    tresult PLUGIN_API addEvent(Event &) override { return kResultFalse; }
};

/* ------------------------------------------------------------------ */
/* A loaded plugin                                                     */
/* ------------------------------------------------------------------ */

/*
 * The host object a view calls back into, chiefly to ask for a different size.
 *
 * A plugin may resize itself the moment it is attached — a plugin remembering how big it
 * was last time — so this has to exist before `attached` is called, not after. Several
 * refuse to open at all without a frame.
 */
class PlugFrame : public IPlugFrame {
public:
    void *window = nullptr; /* the NSWindow we made for it */

    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override {
        if (FUnknownPrivate::iidEqual(iid, IPlugFrame::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IPlugFrame *>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    tresult PLUGIN_API resizeView(IPlugView *view, ViewRect *rect) override {
        if (!rect) return kResultFalse;
        if (window) tonewire_window_resize(window, rect->getWidth(), rect->getHeight());
        /* The plugin expects the view to be told the size it now has; without this the
         * editor draws at its old size inside a window of the new one. */
        if (view) view->onSize(rect);
        return kResultOk;
    }
};

struct Vst3Insert {
    CFBundleRef bundle = nullptr;
    IComponent *component = nullptr;
    IAudioProcessor *processor = nullptr;
    IEditController *controller = nullptr;
    IPlugView *view = nullptr;
    PlugFrame frame;
    void *hostWindow = nullptr;
    bool editorOpen = false;
    bool active = false;
    bool processing = false;
    bool isInstrument = false;

    ParamChanges paramChanges;
    EventList eventList;

    float *inChannels[2] = {nullptr, nullptr};

    /*
     * Multi-output. A drum instrument declares a master bus plus a bus per drum, and VST3
     * is strict that process() must supply a buffer for *every* active output bus. Handing
     * it one buffer while all its buses are active is a contract violation, and a well
     * behaved plugin answers it with silence — which is precisely how MT-PowerDrumKit came
     * up mute. Bus 0 is the strip's stem; the rest render into scratch here (the engine
     * gives them their own strips when it has spare ones, but the plugin writes them all
     * regardless). Mirrors the CLAP host's handling so a VST3 drum kit behaves the same.
     */
    int32 outputBusCount = 0;
    uint32_t maxFrames = 0;
    std::vector<int32> outBusChannels;         /* channels in each output bus */
    std::vector<float> scratchStorage;         /* totalChannels * maxFrames */
    std::vector<float *> outChanPtrs;          /* one pointer per channel, all buses */
    std::vector<AudioBusBuffers> outBusBuffers;

    /* Pitch bend arrives as a wheel value and leaves as a note expression the plugin can
     * use; VST3 has no channel-wide bend of its own. */
    double bendSemitones = 0.0;
};

/* Output buses one instrument can spread across the mixer. Matches TONEWIRE_MAX_OUT_PAIRS. */
constexpr int32 kMaxOutBuses = 16;

/*
 * Read the plugin's output bus layout and lay out the buffers process() will hand it.
 *
 * Called once, after the component is active, so getBusArrangement answers truthfully.
 * Every channel is pointed at its own scratch slice by default; the render then redirects
 * bus 0 (and any bus the engine gave a real strip) at the actual output.
 */
void vst3SetupOutputBuses(Vst3Insert *self, uint32_t max_frames) {
    self->maxFrames = max_frames;
    int32 count = self->component->getBusCount(kAudio, kOutput);
    if (count < 0) count = 0;
    if (count > kMaxOutBuses) count = kMaxOutBuses;
    self->outputBusCount = count;

    int32 totalCh = 0;
    for (int32 i = 0; i < count; i++) {
        SpeakerArrangement arr = SpeakerArr::kStereo;
        if (self->processor->getBusArrangement(kOutput, i, arr) != kResultOk)
            arr = SpeakerArr::kStereo;
        int32 ch = 0;
        for (SpeakerArrangement a = arr; a; a >>= 1) ch += static_cast<int32>(a & 1);
        if (ch < 1) ch = 1;
        self->outBusChannels.push_back(ch);
        totalCh += ch;
    }

    self->scratchStorage.assign(static_cast<size_t>(totalCh) * max_frames, 0.0f);
    self->outChanPtrs.assign(static_cast<size_t>(totalCh), nullptr);
    self->outBusBuffers.assign(static_cast<size_t>(count), AudioBusBuffers{});

    int32 offset = 0;
    for (int32 i = 0; i < count; i++) {
        AudioBusBuffers &b = self->outBusBuffers[i];
        b.numChannels = self->outBusChannels[i];
        b.silenceFlags = 0;
        b.channelBuffers32 = &self->outChanPtrs[offset];
        offset += self->outBusChannels[i];
    }
}

/*
 * Render one block. `outs` holds two pointers per pair the caller wants filled; bus 0's
 * first two channels are the strip's stem. Every other channel — extra channels of a bus,
 * and every bus the caller did not ask for — lands in scratch and is discarded, because
 * the plugin is entitled to a buffer at every index it declared.
 */
void vst3Render(Vst3Insert *self, float *const *outs, int pairs, int frames) {
    if (!self->processor || !self->processing) return;
    if (pairs < 0) pairs = 0;

    /* Reset every channel to its own scratch slice. */
    int32 g = 0;
    for (int32 i = 0; i < self->outputBusCount; i++) {
        for (int32 c = 0; c < self->outBusChannels[i]; c++, g++)
            self->outChanPtrs[g] = &self->scratchStorage[static_cast<size_t>(g) * self->maxFrames];
    }

    /* Redirect the buses the caller gave a strip to the real output, clearing them first
     * for an instrument (nothing feeds in — it is the silent stem it is about to fill). */
    g = 0;
    for (int32 i = 0; i < self->outputBusCount; i++) {
        if (i < pairs) {
            float *l = outs[i * 2];
            float *r = outs[i * 2 + 1];
            if (self->outBusChannels[i] >= 1) self->outChanPtrs[g] = l;
            if (self->outBusChannels[i] >= 2) self->outChanPtrs[g + 1] = r;
            if (self->isInstrument) {
                memset(l, 0, static_cast<size_t>(frames) * sizeof(float));
                if (r != l) memset(r, 0, static_cast<size_t>(frames) * sizeof(float));
            }
        }
        g += self->outBusChannels[i];
    }

    /* An effect processes its stereo input in place (bus 0's l/r); an instrument has none. */
    float *inCh[2] = {nullptr, nullptr};
    AudioBusBuffers input;
    input.numChannels = 2;
    input.silenceFlags = 0;
    if (!self->isInstrument && pairs >= 1) {
        inCh[0] = outs[0];
        inCh[1] = outs[1];
    }
    input.channelBuffers32 = inCh;

    ProcessData data;
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = frames;
    data.numInputs = self->isInstrument ? 0 : 1;
    data.numOutputs = self->outputBusCount;
    data.inputs = self->isInstrument ? nullptr : &input;
    data.outputs = self->outBusBuffers.data();
    data.inputParameterChanges =
        self->paramChanges.queues.empty() ? nullptr : &self->paramChanges;
    data.inputEvents = self->eventList.events.empty() ? nullptr : &self->eventList;

    self->processor->process(data);

    self->paramChanges.queues.clear();
    self->eventList.events.clear();
}

using GetFactoryProc = IPluginFactory *(PLUGIN_API *)();
using BundleEntryProc = bool (*)(CFBundleRef);
using BundleExitProc = bool (*)();

/* Open a .vst3 bundle and run its entry point. macOS plugins expect to be loaded as
 * bundles, not dlopen'd, and several look themselves up through the CFBundleRef. */
CFBundleRef openBundle(const char *path) {
    CFStringRef cfPath = CFStringCreateWithCString(nullptr, path, kCFStringEncodingUTF8);
    if (!cfPath) return nullptr;
    CFURLRef url = CFURLCreateWithFileSystemPath(nullptr, cfPath, kCFURLPOSIXPathStyle, true);
    CFRelease(cfPath);
    if (!url) return nullptr;

    CFBundleRef bundle = CFBundleCreate(nullptr, url);
    CFRelease(url);
    if (!bundle) return nullptr;

    if (!CFBundleLoadExecutable(bundle)) {
        CFRelease(bundle);
        return nullptr;
    }

    auto entry = reinterpret_cast<BundleEntryProc>(
        CFBundleGetFunctionPointerForName(bundle, CFSTR("bundleEntry")));
    if (entry && !entry(bundle)) {
        CFRelease(bundle);
        return nullptr;
    }
    return bundle;
}

void closeBundle(CFBundleRef bundle) {
    if (!bundle) return;
    auto exitProc = reinterpret_cast<BundleExitProc>(
        CFBundleGetFunctionPointerForName(bundle, CFSTR("bundleExit")));
    if (exitProc) exitProc();
    CFRelease(bundle);
}

IPluginFactory *factoryOf(CFBundleRef bundle) {
    auto getFactory = reinterpret_cast<GetFactoryProc>(
        CFBundleGetFunctionPointerForName(bundle, CFSTR("GetPluginFactory")));
    return getFactory ? getFactory() : nullptr;
}

} // namespace

/* ------------------------------------------------------------------ */
/* Scanning                                                            */
/* ------------------------------------------------------------------ */

struct tonewire_vst3_scan {
    struct Entry {
        std::string id;      /* the class UID, hex encoded, so it survives a save file */
        std::string name;
        std::string vendor;
        std::string path;
        bool isInstrument = false;
    };
    std::vector<Entry> entries;
};

namespace {

std::string uidToString(const TUID uid) {
    char text[33];
    for (int i = 0; i < 16; i++) {
        snprintf(text + i * 2, 3, "%02X", static_cast<unsigned char>(uid[i]));
    }
    text[32] = '\0';
    return std::string(text);
}

bool uidFromString(const std::string &text, TUID out) {
    if (text.size() != 32) return false;
    for (int i = 0; i < 16; i++) {
        unsigned value = 0;
        if (sscanf(text.c_str() + i * 2, "%2x", &value) != 1) return false;
        out[i] = static_cast<char>(value);
    }
    return true;
}

void scanBundle(tonewire_vst3_scan *scan, const std::string &path) {
    CFBundleRef bundle = openBundle(path.c_str());
    if (!bundle) return;

    IPluginFactory *factory = factoryOf(bundle);
    if (factory) {
        const int32 count = factory->countClasses();
        for (int32 i = 0; i < count; i++) {
            PClassInfo info;
            if (factory->getClassInfo(i, &info) != kResultOk) continue;
            if (strcmp(info.category, kVstAudioEffectClass) != 0) continue;

            tonewire_vst3_scan::Entry entry;
            entry.id = uidToString(info.cid);
            entry.name = info.name;
            entry.path = path;

            /* The richer class info carries the vendor and the subcategories that say
             * whether this is an instrument. Not every factory offers it. */
            IPluginFactory2 *factory2 = nullptr;
            if (factory->queryInterface(IPluginFactory2::iid, reinterpret_cast<void **>(&factory2)) ==
                kResultOk) {
                PClassInfo2 info2;
                if (factory2->getClassInfo2(i, &info2) == kResultOk) {
                    entry.vendor = info2.vendor;
                    entry.isInstrument = strstr(info2.subCategories, "Instrument") != nullptr;
                }
                factory2->release();
            }
            scan->entries.push_back(entry);
        }
        factory->release();
    }
    closeBundle(bundle);
}

} // namespace

#include <dirent.h>
#include <sys/stat.h>

namespace {

std::string gSearchPath;

void scanDirectory(tonewire_vst3_scan *scan, const std::string &path, int depth) {
    if (depth > 3) return;
    DIR *dir = opendir(path.c_str());
    if (!dir) return;

    while (struct dirent *item = readdir(dir)) {
        if (item->d_name[0] == '.') continue;
        const std::string child = path + "/" + item->d_name;
        const size_t len = strlen(item->d_name);
        if (len > 5 && strcmp(item->d_name + len - 5, ".vst3") == 0) {
            scanBundle(scan, child);
            continue;
        }
        struct stat info;
        if (stat(child.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
            scanDirectory(scan, child, depth + 1);
        }
    }
    closedir(dir);
}

} // namespace

extern "C" {

void tonewire_vst3_set_search_path(const char *path) { gSearchPath = path ? path : ""; }

tonewire_vst3_scan *tonewire_vst3_scan_create(void) {
    auto *scan = new tonewire_vst3_scan();
    if (!gSearchPath.empty()) scanDirectory(scan, gSearchPath, 0);
    if (const char *home = getenv("HOME")) {
        scanDirectory(scan, std::string(home) + "/Library/Audio/Plug-Ins/VST3", 0);
    }
    scanDirectory(scan, "/Library/Audio/Plug-Ins/VST3", 0);
    return scan;
}

uint32_t tonewire_vst3_scan_count(tonewire_vst3_scan *scan) {
    return scan ? static_cast<uint32_t>(scan->entries.size()) : 0;
}

const char *tonewire_vst3_scan_id(tonewire_vst3_scan *scan, uint32_t index) {
    if (!scan || index >= scan->entries.size()) return nullptr;
    return scan->entries[index].id.c_str();
}

const char *tonewire_vst3_scan_name(tonewire_vst3_scan *scan, uint32_t index) {
    if (!scan || index >= scan->entries.size()) return nullptr;
    return scan->entries[index].name.c_str();
}

const char *tonewire_vst3_scan_vendor(tonewire_vst3_scan *scan, uint32_t index) {
    if (!scan || index >= scan->entries.size()) return nullptr;
    return scan->entries[index].vendor.c_str();
}

int tonewire_vst3_scan_is_instrument(tonewire_vst3_scan *scan, uint32_t index) {
    if (!scan || index >= scan->entries.size()) return 0;
    return scan->entries[index].isInstrument ? 1 : 0;
}

void tonewire_vst3_scan_destroy(tonewire_vst3_scan *scan) { delete scan; }

} // extern "C"

/* ------------------------------------------------------------------ */
/* Hosting                                                             */
/* ------------------------------------------------------------------ */

namespace {

void vst3Process(void *opaque, float *left, float *right, int frames) {
    auto *self = static_cast<Vst3Insert *>(opaque);
    float *outs[2] = {left, right};
    vst3Render(self, outs, 1, frames);
}

void vst3ProcessMulti(void *opaque, float *const *outs, int pairs, int frames) {
    vst3Render(static_cast<Vst3Insert *>(opaque), outs, pairs, frames);
}

int vst3OutputPairs(void *opaque) {
    auto *self = static_cast<Vst3Insert *>(opaque);
    return self->outputBusCount > 0 ? self->outputBusCount : 1;
}

void vst3SetParam(void *opaque, int index, float value) {
    auto *self = static_cast<Vst3Insert *>(opaque);
    if (self->paramChanges.queues.size() >= kMaxEvents) return;
    ParamQueue queue;
    queue.id = static_cast<ParamID>(index);
    queue.value = value;
    self->paramChanges.queues.push_back(queue);
}

void vst3Reset(void *opaque) {
    auto *self = static_cast<Vst3Insert *>(opaque);
    self->paramChanges.queues.clear();
    self->eventList.events.clear();
}

/* Close and release the editor. Main thread; see the header on why. */
void vst3CloseEditorOnMain(Vst3Insert *self) {
    if (!self->editorOpen) return;
    if (self->view) {
        self->view->removed();
        self->view->setFrame(nullptr);
        self->view->release();
        self->view = nullptr;
    }
    if (self->hostWindow) {
        tonewire_window_destroy(self->hostWindow);
        self->hostWindow = nullptr;
    }
    self->frame.window = nullptr;
    self->editorOpen = false;
}

void vst3Destroy(void *opaque) {
    auto *self = static_cast<Vst3Insert *>(opaque);
    if (!self) return;

    /* The editor must go before the plugin it belongs to. */
    vst3CloseEditorOnMain(self);

    if (self->controller) {
        self->controller->terminate();
        self->controller->release();
    }
    if (self->processor) {
        if (self->processing) self->processor->setProcessing(false);
        self->processor->release();
    }
    if (self->component) {
        if (self->active) self->component->setActive(false);
        self->component->terminate();
        self->component->release();
    }
    closeBundle(self->bundle);
    delete self;
}

} // namespace

extern "C" {

tonewire_effect *tonewire_vst3_create(const char *plugin_id,
                                  int as_instrument,
                                  double sample_rate,
                                  uint32_t max_frames) {
    if (!plugin_id || sample_rate <= 0.0 || max_frames == 0) return nullptr;

    /* Find which bundle offers this class. Rescanning is cheap beside instantiating. */
    tonewire_vst3_scan *scan = tonewire_vst3_scan_create();
    std::string path;
    for (const auto &entry : scan->entries) {
        if (entry.id == plugin_id) {
            path = entry.path;
            break;
        }
    }
    tonewire_vst3_scan_destroy(scan);
    if (path.empty()) return nullptr;

    TUID uid;
    if (!uidFromString(plugin_id, uid)) return nullptr;

    auto *self = new Vst3Insert();
    self->isInstrument = as_instrument != 0;
    self->bundle = openBundle(path.c_str());
    if (!self->bundle) {
        delete self;
        return nullptr;
    }

    IPluginFactory *factory = factoryOf(self->bundle);
    if (!factory) {
        vst3Destroy(self);
        return nullptr;
    }

    tresult created = factory->createInstance(uid, IComponent::iid,
                                              reinterpret_cast<void **>(&self->component));
    factory->release();
    if (created != kResultOk || !self->component) {
        vst3Destroy(self);
        return nullptr;
    }

    if (self->component->initialize(&gHost) != kResultOk) {
        vst3Destroy(self);
        return nullptr;
    }

    if (self->component->queryInterface(IAudioProcessor::iid,
                                        reinterpret_cast<void **>(&self->processor)) != kResultOk) {
        vst3Destroy(self);
        return nullptr;
    }

    if (self->processor->canProcessSampleSize(kSample32) != kResultOk) {
        /* Everything downstream is 32-bit float; a plugin that cannot do that is not one
         * this host can carry. */
        vst3Destroy(self);
        return nullptr;
    }

    SpeakerArrangement stereo = SpeakerArr::kStereo;
    self->processor->setBusArrangements(as_instrument ? nullptr : &stereo,
                                        as_instrument ? 0 : 1, &stereo, 1);

    const int32 inputBuses = self->component->getBusCount(kAudio, kInput);
    for (int32 i = 0; i < inputBuses; i++) self->component->activateBus(kAudio, kInput, i, true);
    const int32 outputBuses = self->component->getBusCount(kAudio, kOutput);
    for (int32 i = 0; i < outputBuses; i++) self->component->activateBus(kAudio, kOutput, i, true);
    const int32 eventBuses = self->component->getBusCount(kEvent, kInput);
    for (int32 i = 0; i < eventBuses; i++) self->component->activateBus(kEvent, kInput, i, true);

    ProcessSetup setup;
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = static_cast<int32>(max_frames);
    setup.sampleRate = sample_rate;
    if (self->processor->setupProcessing(setup) != kResultOk) {
        vst3Destroy(self);
        return nullptr;
    }

    if (self->component->setActive(true) != kResultOk) {
        vst3Destroy(self);
        return nullptr;
    }
    self->active = true;

    /* Read the output bus layout now the component is active, and lay out the buffers
     * process() will hand it — one per active output bus, not the single buffer that
     * silenced multi-out instruments. */
    vst3SetupOutputBuses(self, max_frames);

    self->processor->setProcessing(true);
    self->processing = true;

    /*
     * The edit controller, which owns the editor.
     *
     * VST3's design splits a plugin in two, and the halves may be separate classes. Some
     * plugins implement both in one object — try that first — otherwise the component
     * names a controller class for the factory to build. A plugin with neither simply has
     * no editor, which is not an error.
     */
    if (self->component->queryInterface(IEditController::iid,
                                        reinterpret_cast<void **>(&self->controller)) != kResultOk) {
        self->controller = nullptr;

        TUID controllerId;
        IPluginFactory *viewFactory = factoryOf(self->bundle);
        if (viewFactory) {
            if (self->component->getControllerClassId(controllerId) == kResultOk) {
                viewFactory->createInstance(controllerId, IEditController::iid,
                                            reinterpret_cast<void **>(&self->controller));
            }
            viewFactory->release();
        }
        if (self->controller && self->controller->initialize(&gHost) != kResultOk) {
            self->controller->release();
            self->controller = nullptr;
        }
    }

    auto *effect = static_cast<tonewire_effect *>(calloc(1, sizeof(tonewire_effect)));
    if (!effect) {
        vst3Destroy(self);
        return nullptr;
    }
    effect->state = self;
    effect->type = TONEWIRE_EFFECT_VST3;
    effect->process = vst3Process;
    effect->process_multi = vst3ProcessMulti;
    effect->output_pairs = vst3OutputPairs;
    effect->set_param = vst3SetParam;
    effect->reset = vst3Reset;
    effect->destroy = vst3Destroy;
    return effect;
}

int tonewire_vst3_accepts_notes(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return 0;
    auto *self = static_cast<Vst3Insert *>(effect->state);
    return self->component && self->component->getBusCount(kEvent, kInput) > 0 ? 1 : 0;
}

void tonewire_vst3_note_on(tonewire_effect *effect, int channel, int key, int velocity) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return;
    auto *self = static_cast<Vst3Insert *>(effect->state);
    if (self->eventList.events.size() >= kMaxEvents) return;

    Event event = {};
    event.busIndex = 0;
    event.sampleOffset = 0;
    event.flags = Event::kIsLive;
    event.type = Event::kNoteOnEvent;
    event.noteOn.channel = static_cast<int16>(channel);
    event.noteOn.pitch = static_cast<int16>(key);
    event.noteOn.velocity = static_cast<float>(velocity) / 127.0f;
    event.noteOn.noteId = -1;
    event.noteOn.tuning = static_cast<float>(self->bendSemitones);
    self->eventList.events.push_back(event);
}

void tonewire_vst3_note_off(tonewire_effect *effect, int channel, int key) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return;
    auto *self = static_cast<Vst3Insert *>(effect->state);
    if (self->eventList.events.size() >= kMaxEvents) return;

    Event event = {};
    event.busIndex = 0;
    event.sampleOffset = 0;
    event.type = Event::kNoteOffEvent;
    event.noteOff.channel = static_cast<int16>(channel);
    event.noteOff.pitch = static_cast<int16>(key);
    event.noteOff.velocity = 0.0f;
    event.noteOff.noteId = -1;
    self->eventList.events.push_back(event);
}

/*
 * VST3 has no channel-wide pitch wheel: bend is a per-note tuning, given when the note
 * starts. Remembering it means a bend written before a note reaches that note; one
 * written during a held note cannot be expressed this way, which is a real limitation of
 * the format rather than of this host.
 */
void tonewire_vst3_pitch_bend(tonewire_effect *effect, int value) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return;
    auto *self = static_cast<Vst3Insert *>(effect->state);
    self->bendSemitones = (static_cast<double>(value) - 8192.0) / 8191.0 * 12.0;
}

} // extern "C"

/* ------------------------------------------------------------------ */
/* Editor                                                              */
/* ------------------------------------------------------------------ */

/*
 * VST3 editors are always embedded: the plugin hands back a view and the host must supply
 * an NSView to put it in. There is no floating mode as CLAP has, so the host window is not
 * optional here the way it is there.
 *
 * Everything runs on the platform main thread, as AppKit requires and as the rest of the
 * plugin lifecycle already does.
 */

namespace {

struct EditorArgs {
    Vst3Insert *self;
    const char *title;
    int result;
};

void vst3OpenEditorOnMain(void *ctx) {
    auto *args = static_cast<EditorArgs *>(ctx);
    Vst3Insert *self = args->self;
    args->result = -1;

    if (self->editorOpen) {
        if (self->hostWindow) tonewire_window_show(self->hostWindow);
        args->result = 0;
        return;
    }
    if (!self->controller) return;

    self->view = self->controller->createView(ViewType::kEditor);
    if (!self->view) return;

    if (self->view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultOk) {
        self->view->release();
        self->view = nullptr;
        return;
    }

    ViewRect rect = {};
    if (self->view->getSize(&rect) != kResultOk || rect.getWidth() <= 0) {
        rect.left = 0;
        rect.top = 0;
        rect.right = 640;
        rect.bottom = 480;
    }

    self->hostWindow = tonewire_window_create(rect.getWidth(), rect.getHeight(), args->title);
    if (!self->hostWindow) {
        self->view->release();
        self->view = nullptr;
        return;
    }

    /* The frame goes on before attaching: a plugin may ask to be resized during attach,
     * and without a frame to ask it either opens at the wrong size or refuses. */
    self->frame.window = self->hostWindow;
    self->view->setFrame(&self->frame);

    if (self->view->attached(tonewire_window_view(self->hostWindow), kPlatformTypeNSView) !=
        kResultOk) {
        self->view->setFrame(nullptr);
        self->view->release();
        self->view = nullptr;
        tonewire_window_destroy(self->hostWindow);
        self->hostWindow = nullptr;
        self->frame.window = nullptr;
        return;
    }

    tonewire_window_show(self->hostWindow);
    self->editorOpen = true;
    args->result = 0;
}

void vst3CloseEditorTrampoline(void *ctx) {
    vst3CloseEditorOnMain(static_cast<Vst3Insert *>(ctx));
}

} // namespace

extern "C" {

int tonewire_vst3_gui_available(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return 0;
    auto *self = static_cast<Vst3Insert *>(effect->state);
    return self->controller != nullptr ? 1 : 0;
}

int tonewire_vst3_gui_open(tonewire_effect *effect, const char *title) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return -1;
    EditorArgs args = {static_cast<Vst3Insert *>(effect->state), title, -1};
    tonewire_run_on_main(vst3OpenEditorOnMain, &args);
    return args.result;
}

void tonewire_vst3_gui_close(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return;
    tonewire_run_on_main(vst3CloseEditorTrampoline, effect->state);
}

int tonewire_vst3_gui_is_open(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_VST3) return 0;
    return static_cast<Vst3Insert *>(effect->state)->editorOpen ? 1 : 0;
}

} // extern "C"
