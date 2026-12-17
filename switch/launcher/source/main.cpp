#include "../../SwitchSettings.h"

#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdarg>
#include <cmath>
#include <map>
#include <unordered_map>
#include <iterator>
#include <array>
#include <climits>
#include <string>
#include <string_view>
#include <vector>
#include <algorithm>
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <unordered_set>
#include <utility>
#include <deque>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <dirent.h>

#include "griddb.h"
#include "ui_audio.h"
#include "retroachievements.h"
#include "launcher_update.h"
#include "localization.h"
#include "ui_kit.h"
#include "SwitchStorage.h"

#ifdef __SWITCH2__
#include "nx2_platform.h"
#else
#include <usbhsfs.h>
#include "forwarder.h"
#endif

// SDL uses Xbox button names.
#define BTN_CONFIRM  SDL_CONTROLLER_BUTTON_B
#define BTN_CANCEL   SDL_CONTROLLER_BUTTON_A
#define BTN_X        SDL_CONTROLLER_BUTTON_Y
#define BTN_Y        SDL_CONTROLLER_BUTTON_X

// ARMSX2-nx's data root. The cores read inis/PCSX2.ini (the settings written here before each launch) and launch.ini
// (the game to boot and this launcher's path, to come back to), and keep their own folders (memcards, sstates, ...)
// under it.
static const char *DATA_DIR    = "sdmc:/switch/armsx2-nx";
static const char *LAUNCHER_INI= "sdmc:/switch/armsx2-nx/launcher.ini";
static const char *INIS_DIR    = "sdmc:/switch/armsx2-nx/inis";
static const char *EMU_INI     = "sdmc:/switch/armsx2-nx/inis/PCSX2.ini";
static const char *LAUNCH_INI  = "sdmc:/switch/armsx2-nx/launch.ini";
// Written by a core whose game could not start (it has no screen of its own for that): shown here, then removed.
static const char *LAUNCH_ERROR= "sdmc:/switch/armsx2-nx/launch_error.txt";
static const char *LOGS_DIR    = "sdmc:/switch/armsx2-nx/logs";
static const char *LAUNCHER_LOG= "sdmc:/switch/armsx2-nx/logs/launcher.log";
static const char *LAUNCHER_PREV_LOG= "sdmc:/switch/armsx2-nx/logs/launcher.prev.log";
static const char *COVERS_DIR  = "sdmc:/switch/armsx2-nx/covers";
static const char *GAMECFG_DIR = "sdmc:/switch/armsx2-nx/gamecfg";
static const char *DEF_GAMEDIR = "sdmc:/switch/armsx2-nx/games";
static const char *BIOS_DIR    = "sdmc:/switch/armsx2-nx/bios";
static const char *MEMCARDS_DIR= "sdmc:/switch/armsx2-nx/memcards";
// Frame generation's shaders come from the user's own Lossless.dll (Lossless Scaling), in the folder homebrew shares or
// in ARMSX2-nx's own.
static const char *LSFG_SHARED_DIR= "sdmc:/config/lsfg";
static const char *LSFG_SHARED_DLL= "sdmc:/config/lsfg/Lossless.dll";
static const char *LSFG_DIR    = "sdmc:/switch/armsx2-nx/lsfg";
static const char *LSFG_DLL    = "sdmc:/switch/armsx2-nx/lsfg/Lossless.dll";
#ifdef __SWITCH2__
static const char *EMU_HOST_DIR= "sdmc:/switch/armsx2-nx/.emu";
static const char *LAUNCHER_NRO= "sdmc:/switch/armsx2-nx2.nro";
#else
// (one SD card serves both consoles: the Switch's cores have a folder of their own)
static const char *EMU_HOST_DIR= "sdmc:/switch/armsx2-nx/.emu-switch";
static const char *LAUNCHER_NRO= "sdmc:/switch/armsx2-nx.nro";
// The HOME Menu forwarders' configs (forwarder.cpp)
static const char *FORWARDERS_DIR= "sdmc:/switch/armsx2-nx/forwarders";
#endif
static std::string g_launcherNroPath = LAUNCHER_NRO;

// CPU boost for the launcher's own heavy work (file transfers, busy tasks, extracting a core).
static void setLauncherCpuBoost(bool enabled) {
#ifdef __SWITCH2__
  nx2SetCpuBoost(enabled);
#else
  appletSetCpuBoostMode(enabled?ApmCpuBoostMode_FastLoad:ApmCpuBoostMode_Normal);
#endif
}

#ifndef __SWITCH2__
// USB drives (libusbhsfs, the Switch only: kaiHEN's usb:hs never answers on the Switch 2), mounted as ums0:/, ums1:/...
// in the background once initialized. The cores mount them again (read-only) for the game the launcher hands over.
static bool g_usbReady = false;

static void initializeUsbStorage() {
  usbHsFsSetFileSystemMountFlags(UsbHsFsMountFlags_ReplayJournal|UsbHsFsMountFlags_ShowHiddenFiles);
  const Result result=usbHsFsInitialize(0);
  g_usbReady=R_SUCCEEDED(result);
}

static void shutdownUsbStorage() {
  if(g_usbReady) usbHsFsExit();
  g_usbReady=false;
}

struct UsbDrive { std::string root,product,detail; };
static std::vector<UsbDrive> usbDrives() {
  std::vector<UsbDrive> drives;
  if(!g_usbReady) return drives;
  const u32 count=usbHsFsGetMountedDeviceCount();
  if(!count) return drives;
  std::vector<UsbHsFsDevice> devices(count);
  const u32 listed=usbHsFsListMountedDevices(devices.data(),count);
  for(u32 i=0;i<listed;i++){
    const UsbHsFsDevice &device=devices[i];
    std::string product=device.product_name;
    if(product.empty()) product=device.manufacturer;
    const char *fs=device.fs_type==UsbHsFsDeviceFileSystemType_FAT12?"FAT12":
                   device.fs_type==UsbHsFsDeviceFileSystemType_FAT16?"FAT16":
                   device.fs_type==UsbHsFsDeviceFileSystemType_FAT32?"FAT32":
                   device.fs_type==UsbHsFsDeviceFileSystemType_exFAT?"exFAT":
                   device.fs_type==UsbHsFsDeviceFileSystemType_NTFS?"NTFS":"USB";
    drives.push_back({std::string(device.name)+"/",product,
                      std::string(fs)+(device.write_protect?", read-only":"")});
  }
  return drives;
}
#endif

// The launcher's log. Every line is flushed: on the Switch 2 a crash leaves no report behind.
static FILE *g_logFile = nullptr;
static void launcherLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void launcherLog(const char *format, ...) {
  if(!g_logFile) return;
  const unsigned long long ms=armTicksToNs(armGetSystemTick())/1000000ULL;
  fprintf(g_logFile,"[%6llu.%03llu] ",ms/1000,ms%1000);
  va_list args;
  va_start(args,format);
  vfprintf(g_logFile,format,args);
  va_end(args);
  fputc('\n',g_logFile);
  fflush(g_logFile);
}
static void openLauncherLog() {
  mkdir("sdmc:/switch",0777);
  mkdir(DATA_DIR,0777);
  mkdir(LOGS_DIR,0777);
  // The previous run's log stays next to this one: a crash is only told by the log it left.
  remove(LAUNCHER_PREV_LOG);
  rename(LAUNCHER_LOG,LAUNCHER_PREV_LOG);
  g_logFile=fopen(LAUNCHER_LOG,"w");
}
static void closeLauncherLog() {
  if(g_logFile) fclose(g_logFile);
  g_logFile=nullptr;
}

struct KV { std::string k, v; };
struct Store {
  std::vector<KV> kv;
  mutable std::unordered_map<std::string,size_t> index;
  mutable size_t indexedSize=SIZE_MAX;
};

static Store g_global;
static Store g_game;
static Store g_titles;
static Store g_library;
static Store *g_active = &g_global;
static const char *TITLES_INI = "sdmc:/switch/armsx2-nx/titles.ini";
static LauncherLocalization g_localization;

static const char* tr(const char* source)
{
  return source ? g_localization.Translate(source).data() : "";
}

static std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}
static void ensureStoreIndex(const Store &s) {
  if(s.indexedSize==s.kv.size())return;
  s.index.clear();s.index.reserve(s.kv.size());
  for(size_t item=0;item<s.kv.size();item++)s.index[s.kv[item].k]=item;
  s.indexedSize=s.kv.size();
}
static void invalidateStoreIndex(Store &s) {
  s.index.clear();s.indexedSize=SIZE_MAX;
}
static const char *storeGet(Store &s, const char *key, const char *def) {
  ensureStoreIndex(s);const auto found=s.index.find(key);
  return found==s.index.end()?def:s.kv[found->second].v.c_str();
}
static void storeSet(Store &s, const char *key, const char *val) {
  ensureStoreIndex(s);const auto found=s.index.find(key);
  if(found!=s.index.end()){s.kv[found->second].v=val;return;}
  s.kv.push_back({key,val});s.index[s.kv.back().k]=s.kv.size()-1;s.indexedSize=s.kv.size();
}
static void storeRemove(Store &s, const char *key) {
  ensureStoreIndex(s);const auto found=s.index.find(key);if(found==s.index.end())return;
  s.kv.erase(s.kv.begin()+found->second);invalidateStoreIndex(s);
}
static bool storeHas(const Store &s, const char *key) {
  ensureStoreIndex(s);return s.index.find(key)!=s.index.end();
}
static void storeRemovePrefix(Store &s, const char *prefix) {
  const size_t length = strlen(prefix);
  s.kv.erase(std::remove_if(s.kv.begin(), s.kv.end(), [&](const KV &entry) {
    return entry.k.compare(0, length, prefix) == 0;
  }), s.kv.end());
  invalidateStoreIndex(s);
}
static bool recoverAtomicFile(const std::string &path);
static void storeLoad(Store &s, const char *path, bool sectionKeys = false) {
  s.kv.clear();
  invalidateStoreIndex(s);
  if (!recoverAtomicFile(path)) return;
  FILE *f = fopen(path, "r");
  if (!f) return;
  std::string section;
  char line[2048];
  while (fgets(line, sizeof(line), f)) {
    std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    if (t[0] == '[') {
      if (sectionKeys && t.back() == ']') section = trim(t.substr(1, t.size() - 2));
      continue;
    }
    size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(t.substr(0, eq)), v = trim(t.substr(eq + 1));
    if (!k.empty() && (!sectionKeys || !section.empty()))
      s.kv.push_back({ sectionKeys ? section + "/" + k : k, v });
  }
  fclose(f);
}

static bool queryRegularFile(const std::string &path, bool &exists) {
  struct stat st{};
  if (stat(path.c_str(), &st) == 0) {
    exists = true;
    return S_ISREG(st.st_mode);
  }
  exists = false;
  return errno == ENOENT;
}

static bool regularFileExists(const std::string &path) {
  bool exists = false;
  return queryRegularFile(path, exists) && exists;
}

// This launcher's NRO (argv[0]): the cores chainload it when a game ends, and the updater replaces it.
static std::string resolveLauncherPath(const char *argument) {
  std::string path=argument?argument:"";
  if(path.rfind("/switch/",0)==0) path.insert(0,"sdmc:");
  else if(path.rfind("switch/",0)==0) path.insert(0,"sdmc:/");
  if(path.rfind("sdmc:/",0)!=0||path.size()>=FS_MAX_PATH||path.find_first_of("\"\r\n")!=std::string::npos) return {};
  std::string extension=path.size()>=4?path.substr(path.size()-4):std::string();
  std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char c){ return (char)std::tolower(c); });
  return extension==".nro"&&regularFileExists(path)?path:std::string();
}

static bool normalizeLauncherTheme(Store &values){
  const char *theme=storeGet(values,"Wrapper/Theme","animated");
  if(!strcmp(theme,"animated")||!strcmp(theme,"classic")) return false;
  storeSet(values,"Wrapper/Theme","animated");
  return true;
}

static bool setStoreDefault(Store &store,const char *key,const char *value) {
  if(storeHas(store,key)) return false;
  storeSet(store,key,value);
  return true;
}

static bool setStoreValue(Store &store,const char *key,const char *value) {
  if(!strcmp(storeGet(store,key,""),value)&&storeHas(store,key)) return false;
  storeSet(store,key,value);
  return true;
}

static bool normalizeRetroAchievementsStore(Store &store) {
  bool changed=false;
  changed|=setStoreDefault(store,"Achievements/Enabled","false");
  changed|=setStoreDefault(store,"Achievements/Username","");
  changed|=setStoreDefault(store,"Achievements/Token","");
  changed|=setStoreDefault(store,"Achievements/ChallengeMode","false");
  changed|=setStoreDefault(store,"Achievements/Notifications","true");
  changed|=setStoreDefault(store,"Achievements/SoundEffects","true");
  changed|=setStoreDefault(store,"Achievements/NotificationsDuration","5");
  if((!storeGet(store,"Achievements/Username","")[0]||
      !storeGet(store,"Achievements/Token","")[0])&&
      !strcmp(storeGet(store,"Achievements/Enabled","false"),"true"))
    changed|=setStoreValue(store,"Achievements/Enabled","false");
  return changed;
}

static void applyGlobalRetroAchievementsSettings(Store &effective) {
  storeRemovePrefix(effective,"Achievements/");
  for(const auto &entry:g_global.kv)
    if(entry.k.compare(0,13,"Achievements/")==0)
      storeSet(effective,entry.k.c_str(),entry.v.c_str());
  normalizeRetroAchievementsStore(effective);
}

static bool recoverAtomicFile(const std::string &path) {
  const std::string tmp = path + ".tmp";
  const std::string old = path + ".old";
  bool currentExists = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, currentExists) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists)) return false;
  if (!currentExists && oldExists) {
    if (rename(old.c_str(), path.c_str()) != 0) return false;
    fsdevCommitDevice("sdmc");
    currentExists = true;
    oldExists = false;
  }
  if (tmpExists && remove(tmp.c_str()) != 0) return false;
  if (currentExists && oldExists && remove(old.c_str()) != 0) return false;
  if (tmpExists || oldExists) fsdevCommitDevice("sdmc");
  return true;
}

static bool replaceAtomic(const std::string &path, const std::string &tmp) {
  const std::string old = path + ".old";
  bool hadCurrent = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, hadCurrent) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists) || !tmpExists) return false;
  if (oldExists && remove(old.c_str()) != 0) return false;
  if (hadCurrent && rename(path.c_str(), old.c_str()) != 0) return false;
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    if (hadCurrent) {
      rename(old.c_str(), path.c_str());
      fsdevCommitDevice("sdmc");
    }
    return false;
  }
  fsdevCommitDevice("sdmc");
  if (hadCurrent && remove(old.c_str()) == 0) fsdevCommitDevice("sdmc");
  return true;
}

static bool writeAtomicText(const std::string &path, const std::string &text) {
  const std::string tmp = path + ".tmp";
  if (!recoverAtomicFile(path)) return false;
  FILE *file = fopen(tmp.c_str(), "wb");
  if (!file) return false;
  bool ok = fwrite(text.data(), 1, text.size(), file) == text.size();
  if (fflush(file) != 0 || fsync(fileno(file)) != 0) ok = false;
  if (fclose(file) != 0) ok = false;
  if (!ok) { remove(tmp.c_str()); return false; }
  if (!replaceAtomic(path, tmp)) { remove(tmp.c_str()); return false; }
  return true;
}

static bool storeSave(Store &s, const char *path) {
  mkdir(DATA_DIR, 0777);
  std::string text = "# ARMSX2-nx launcher\n";
  for (auto &e : s.kv) text += e.k + " = " + e.v + "\n";
  return writeAtomicText(path, text);
}

// The cores' settings: inis/PCSX2.ini, PCSX2's base settings layer ([Section] then Key = Value). The launcher's keys are
// "Section/Key" (the section is everything before the last '/'); only the keys of these sections are written, so what
// the cores saved themselves stays as it was.
using namespace SwitchSettings;

static bool emulatorSettingsKey(const std::string &key) {
  static const char *const sections[]={"EmuCore","SPU2","Framerate","Achievements","Pad","Pad1","Pad2","Pad3","Pad4","Pad5","Pad6","Pad7","Pad8","MemoryCards",
                                       "Logging","Filenames","DEV9","Switch"};
  for(const char *section:sections){
    const size_t length=strlen(section);
    if(key.size()>length&&key.compare(0,length,section)==0&&key[length]=='/') return true;
  }
  return false;
}

static bool settingsTableKey(const std::string &key) {
  for(const Screen &screen:g_screens)
    for(int i=0;i<screen.n;i++)
      if(screen.opts[i].key&&key==screen.opts[i].key) return true;
  return false;
}

// The three switches a clamping mode is in PCSX2 (expandClampingModes).
static bool clampSwitchKey(const std::string &key) {
  const std::string prefix=std::string(RECOMPILER_SECTION)+"/";
  if(!key.starts_with(prefix)) return false;
  const std::string name=key.substr(prefix.size());
  for(const auto &clamp:CLAMP_MODES)
    if(name==clamp.overflow||name==clamp.extra||name==clamp.full) return true;
  return false;
}

// Remove: keys taken out of PCSX2.ini, so the cores read their own defaults for them again.
static bool writeEmulatorSettings(const Store &settings,const std::vector<std::string> &remove={}) {
  struct Section { std::string name; std::vector<std::string> lines; };
  std::vector<Section> sections(1);  // [0] holds what comes before the first [section]
  if(!recoverAtomicFile(EMU_INI)) return false;
  if(FILE *file=fopen(EMU_INI,"r")){
    char line[2048];
    while(fgets(line,sizeof(line),file)){
      std::string text=line;
      while(!text.empty()&&(text.back()=='\n'||text.back()=='\r')) text.pop_back();
      const std::string trimmed=trim(text);
      if(trimmed.size()>=2&&trimmed.front()=='['&&trimmed.back()==']')
        sections.push_back({trimmed.substr(1,trimmed.size()-2),{}});
      else sections.back().lines.push_back(text);
    }
    fclose(file);
  }
  auto keyOf=[](const std::string &line){
    const size_t equals=line.find('=');
    return equals==std::string::npos?std::string{}:trim(line.substr(0,equals));
  };
  auto set=[&](const std::string &sectionName,const std::string &key,const std::string &value){
    auto section=std::find_if(sections.begin()+1,sections.end(),[&](const Section &item){ return item.name==sectionName; });
    if(section==sections.end()){ sections.push_back({sectionName,{}}); section=sections.end()-1; }
    for(auto &line:section->lines) if(keyOf(line)==key){ line=key+" = "+value; return; }
    auto end=section->lines.end();
    while(end!=section->lines.begin()&&trim(*(end-1)).empty()) --end;
    section->lines.insert(end,key+" = "+value);
  };
  // No [UI] SettingsVersion here: a core that finds none writes PCSX2's defaults, then puts these keys back.
  for(const auto &entry:settings.kv){
    if(!emulatorSettingsKey(entry.k)) continue;
    const size_t slash=entry.k.rfind('/');
    set(entry.k.substr(0,slash),entry.k.substr(slash+1),entry.v);
  }
  for(const std::string &key:remove){
    const size_t slash=key.rfind('/');
    if(slash==std::string::npos) continue;
    const std::string sectionName=key.substr(0,slash),name=key.substr(slash+1);
    for(auto section=sections.begin()+1;section!=sections.end();++section)
      if(section->name==sectionName)
        std::erase_if(section->lines,[&](const std::string &line){ return keyOf(line)==name; });
  }

  std::string text;
  for(size_t index=0;index<sections.size();index++){
    if(index>0) text+="["+sections[index].name+"]\n";
    for(const auto &line:sections[index].lines) text+=line+"\n";
    if(index>0&&(sections[index].lines.empty()||!trim(sections[index].lines.back()).empty())) text+="\n";
  }
  mkdir(INIS_DIR,0777);
  return writeAtomicText(EMU_INI,text);
}

// The account in the cores' settings follows the launcher's, sign-out included.
static bool syncRetroAchievementsToEmulatorConfig() {
  Store achievements;
  applyGlobalRetroAchievementsSettings(achievements);
  const bool saved=writeEmulatorSettings(achievements);
  launcherLog("RetroAchievements settings %s PCSX2.ini",saved?"written to":"could not be written to");
  return saved;
}

static const char *iniGet(const char *key, const char *def) {
  if (g_active == &g_game)
    return storeHas(g_game,key) ? storeGet(g_game,key,def) : storeGet(g_global,key,def);
  return storeGet(*g_active, key, def);
}
static void iniSet(const char *key, const char *val) { storeSet(*g_active, key, val); }

static bool populateMissingSettings() {
  Store emulator;
  storeLoad(emulator, EMU_INI, true);
  bool changed = false;
  for (const Screen &screen : g_screens) {
    for (int i = 0; i < screen.n; i++) {
      const Opt &option = screen.opts[i];
      if (!option.key || storeHas(g_global, option.key) || !strcmp(option.key, BOOT_ELF_KEY)) continue;
      const char *value = emulatorSettingsKey(option.key) ? storeGet(emulator, option.key, option.def) : option.def;
      for(const auto &clamp:CLAMP_MODES) {
        if(strcmp(option.key,clamp.key)!=0) continue;
        auto enabled=[&](const char *key, bool fallback) {
          const std::string path=std::string(RECOMPILER_SECTION)+"/"+key;
          const char *value=storeGet(emulator,path.c_str(),fallback?"true":"false");
          return strcmp(value,"true")==0||strcmp(value,"1")==0;
        };
        value=enabled(clamp.full,false)?"3":enabled(clamp.extra,false)?"2":enabled(clamp.overflow,true)?"1":"0";
        break;
      }
      if (option.ch == C_bool) {
        if (!strcmp(value, "0")) value = "false";
        else if (!strcmp(value, "1")) value = "true";
      }
      // A core value no choice offers (EthApi "Unset") starts as the launcher's default instead.
      if (option.type == OT_CHOICE && std::none_of(option.ch, option.ch + option.nch,
                                                   [&](const Choice &choice) { return !strcmp(choice.val, value); }))
        value = option.def;
      storeSet(g_global, option.key, value);
      changed = true;
    }
  }
  return changed;
}

// Settings an older launcher showed that no screen has any more, out of launcher.ini and PCSX2.ini both: the cores go
// back to their own defaults instead of keeping a value nobody can change.
static bool dropRetiredSettings() {
  static const char *const launcherPrefixes[]={"Achievements/","Artwork/","Browser/","Library/","Storage/","Wrapper/"};
  std::vector<std::string> retired;
  for(const auto &entry:g_global.kv){
    if(std::any_of(std::begin(launcherPrefixes),std::end(launcherPrefixes),
                   [&](const char *prefix){ return entry.k.starts_with(prefix); }))
      continue;
    if(!settingsTableKey(entry.k)) retired.push_back(entry.k);
  }
  if(retired.empty()) return false;
  for(const auto &key:retired) storeRemove(g_global,key.c_str());
  launcherLog("%zu retired settings removed",retired.size());
  if(!writeEmulatorSettings(Store{},retired)) launcherLog("PCSX2.ini: retired settings could not be removed");
  return true;
}

// A game's own on/off for the three threads becomes the On or Off of the choice that replaced it, as the core does for
// its game files (VMManager::Internal::MigrateGameSettings). The launcher's base settings drop the old keys instead.
static void migrateThreadChoices(Store &game) {
  static const char *const keys[][2]={
    {"EmuCore/Speedhacks/vuThread","EmuCore/Speedhacks/VU1ThreadChoice"},
    {"EmuCore/Speedhacks/iopThread","EmuCore/Speedhacks/IOPThreadChoice"},
    {"EmuCore/GS/GSBackThreadMode","EmuCore/GS/GSSplitChoice"},
  };
  for(const auto &key:keys){
    const char *old=storeGet(game,key[0],nullptr);
    if(!old) continue;
    const bool on=*old&&strcmp(old,"false")!=0&&strcmp(old,"0")!=0;
    if(!storeHas(game,key[1])) storeSet(game,key[1],on?"1":"2");
    storeRemove(game,key[0]);
  }
}

// Clamping modes are one choice in the launcher and separate switches in PCSX2.
static void expandClampingModes(Store &effective) {
  for(const auto &clamp:CLAMP_MODES){
    const char *value=storeGet(effective,clamp.key,nullptr);
    if(!value) continue;
    const int mode=atoi(value);
    const std::string prefix=std::string(RECOMPILER_SECTION)+"/";
    storeSet(effective,(prefix+clamp.overflow).c_str(),mode>=1?"true":"false");
    storeSet(effective,(prefix+clamp.extra).c_str(),mode>=2?"true":"false");
    storeSet(effective,(prefix+clamp.full).c_str(),mode>=3?"true":"false");
  }
}

#ifndef __SWITCH2__
// The CPU cores this process may use out of the Switch's four: a status row of the launcher's own, first on the
// Emulation page. The HOME Menu forwarder's NPDM grants all four; the album applet leaves core 3 to the system.
static constexpr char CPU_CORES_KEY[] = "cpu-cores";
static constexpr int CPU_CORES_TOTAL = 4;
static int allowedCpuCores() {
  u64 mask=0;
  if(R_FAILED(svcGetInfo(&mask,InfoType_CoreMask,CUR_PROCESS_HANDLE,0))) return 3;
  const int cores=__builtin_popcountll(mask&0xF);
  return cores?cores:3;
}
static bool isCpuCoresRow(const Opt &option) { return option.key&&!strcmp(option.key,CPU_CORES_KEY); }

static constexpr auto S_emuWithCores=[]{
  constexpr Opt cores{"Allowed CPU cores",CPU_CORES_KEY,OT_STATUS,nullptr,0,0,0,0,nullptr,0,nullptr,nullptr,1,nullptr,false};
  std::array<Opt,std::size(S_emu)+1> options{};
  options[0]=cores;
  for(std::size_t i=1;i<options.size();++i) options[i]=S_emu[i-1];
  return options;
}();
#endif

// A settings page as the launcher shows it: the shared table's, with the launcher's rows (the Switch's cores row).
static Screen launcherScreen(int screen) {
#ifndef __SWITCH2__
  if(screen==SCR_EMU) return MakeScreen(g_screens[screen].title,S_emuWithCores);
#endif
  return g_screens[screen];
}

struct SettingHelpEntry {
  const char *key;
  const char *kind;
  const char *text;
};

static const SettingHelpEntry SETTING_HELP[] = {
  {"Pad1/SwitchAnalog", "Controller mapping",
   "Maps the DualShock 2's ANALOG button, which switches the controller between digital and analog mode unless the game has locked it. Some games start in digital mode, where the sticks do nothing until it is pressed."},
  {"Pad2/SwitchAnalog", "Controller mapping",
   "Maps the DualShock 2's ANALOG button, which switches the controller between digital and analog mode unless the game has locked it. Some games start in digital mode, where the sticks do nothing until it is pressed."},
  {"Wrapper/Language", "Launcher language",
   "Selects the language used by the launcher. System follows the language configured on the Switch. Game names, paths, server messages and user-entered text are never translated."},
#ifdef __SWITCH2__
  {CPU_BOOST_KEY, "Console clocks", "Keeps CPU boost active throughout the game. It raises the CPU clock and lowers the GPU clock. The quick menu can change it for the current session."},
  {GAMESHARE_SWAP_KEY, "GameShare",
   "Press Minus on a game to play it with another Nintendo Switch or Switch 2 console. Chooses which controller the other console plays: controller 2, or controller 1 while this console's controller becomes controller 2. The quick menu of either console can change it during play."},
#else
  {CPU_CORES_KEY, "Performance",
   "How many of the Switch's four CPU cores this process may use. With four, ARMSX2 keeps audio output, audio time-stretching, input polling and disc decompression on core 3, off the EE, VU and GS cores, and lets helper threads use its idle time. The HOME Menu shortcut runs on all four."},
#endif
  {AUDIO_BACKEND_KEY, "Audio backend",
   "audren plays the sound through the console's audio renderer, which resamples and mixes it on the audio DSP. audout is the older output that the CPU feeds directly; use it if a game has no sound or crackles with audren."},
  {FRAMEGEN_KEY, "Frame generation",
#ifdef __SWITCH2__
   "Synthesizes intermediate frames from user-supplied Lossless.dll for smoother 2x-4x or adaptive presentation (NTSC 30/60 and PAL 25/50 FPS). It does not increase emulation speed and may add artifacts or latency. Available with Vulkan and Drako3D. Open the in-game quick menu with L + R + Plus to toggle generated frames."},
#else
   "Synthesizes intermediate frames from user-supplied Lossless.dll for smoother 2x or adaptive 60 Hz presentation (NTSC 30 and PAL 25 FPS). It does not increase emulation speed and may add artifacts or latency. Available with Vulkan and Deko3D. Open the in-game quick menu with L + R + Plus to toggle generated frames."},
#endif
  {FRAMEGEN_MODE_KEY, "Frame generation scheduler",
   "Adaptive dynamically paces integer and fractional frames (e.g. PAL 25->60 Hz or variable framerates) to hit the target FPS and passes native-rate games through with zero overhead. Fixed (2x-4x) uses a locked multiplier clamped to display refresh."},
  {FRAMEGEN_MULTIPLIER_KEY, "Frame generation multiplier",
#ifdef __SWITCH2__
   "Sets the fixed frame-generation multiplier: 2x, 3x, or 4x. Higher multipliers (3x/4x) require more GPU time and memory and are most useful at 120 Hz or for 25/30 FPS games."},
#else
   "Sets the fixed frame-generation multiplier: 2x, 3x, or 4x. On Switch 1 (60 Hz), 2x is recommended for 25/30 FPS games; 3x is mainly for heavy slowdowns, and 4x has higher VRAM and GPU cost."},
#endif
  {FRAMEGEN_TARGET_FPS_KEY, "Adaptive target frame rate",
#ifdef __SWITCH2__
   "Target output frame rate used by Adaptive mode. Auto follows the active display refresh rate (60 Hz or 120 Hz)."},
#else
   "Target output frame rate used by Adaptive mode. Auto targets 60 Hz; choose 50 FPS for clean 2x PAL pacing."},
#endif
  {FRAMEGEN_FLOW_KEY, "Frame generation quality",
#ifdef __SWITCH2__
   "Sets the resolution used for optical-flow analysis. Quarter resolution uses the least GPU time and memory; Half resolution keeps more motion detail and is the Switch 2 default; Full resolution keeps the most and costs the most."},
#else
   "Sets the resolution used for optical-flow analysis. Quarter resolution uses the least GPU time and memory and is the Switch default; Half resolution keeps more motion detail; Full resolution keeps the most and costs the most."},
#endif
  {FRAMEGEN_PERFORMANCE_KEY, "Frame generation performance",
   "Uses LSFG's lighter performance-oriented processing path. Disable it only when you prefer image quality and have enough GPU headroom."},
#ifdef __SWITCH2__
  {FRAMEGEN_FP16_KEY, "Half-precision compute (FP16)",
   "Requests Lossless.dll's FP16 compute shaders on Switch 2 (Vulkan NVK shaderFloat16 and Drako3D). Automatically falls back to FP32 if the driver or shader compiler does not support FP16."},
  {FRAMEGEN_120HZ_KEY, "Frame generation",
   "Docked, switches the output to 120 Hz (1440p or 1080p, the TV's 120 Hz mode) so that frame generation can double 50/60 FPS games to 100/120 FPS. It is used only while the game runs at 50/60 FPS. Off, the output stays at the TV's resolution (up to 4K at 60 Hz). Handheld always runs at 120 Hz."},
#endif
  {MAKO_SCALER_KEY, "Open MAKO Spatial Scaler",
   "Single-pass sharpened cubic spatial upscaler with contrast-aware anti-ringing and bounded local sharpening (GPL-3.0-or-later, from MAKO). Works on Vulkan and native Deko3D/Drako3D independently of frame generation and without Lossless.dll."},
  {MAKO_SHARPNESS_KEY, "MAKO Scaler sharpness",
   "Controls the filter sharpness and bounded local contrast enhancement for the MAKO Spatial Scaler (0% to 100%)."},
  {MAKO_SMAA_KEY, "Open MAKO SMAA 1x",
   "Three-pass compute Subpixel Morphological Antialiasing (HIGH preset, MIT license via MAKO). Smooths jagged edges on Vulkan and native Deko3D/Drako3D independently of frame generation and without Lossless.dll."},
  {"EmuCore/GS/Renderer", "Graphics backend",
#ifdef __SWITCH2__
   "Chooses the core the game runs in. Drako3D renders PS2 GS draws natively on the Switch 2 GPU; Vulkan runs PCSX2's Vulkan renderer on mesa-nx's NVK driver; OpenGL runs PCSX2's OpenGL renderer on mesa-nx's NVC0 driver, or on Zink over NVK. Each renderer's core is its own program, started by the launcher. Frame generation works with Vulkan and Drako3D."},
#else
   "Chooses the core the game runs in. Deko3D renders PS2 GS draws natively on the Switch GPU; Vulkan runs PCSX2's Vulkan renderer on mesa-nx's NVK driver; OpenGL runs PCSX2's OpenGL renderer on mesa-nx's NVC0 driver, or on Zink over NVK. Each renderer's core is its own program, started by the launcher. Frame generation works with Vulkan and Deko3D."},
#endif
  {"EmuCore/GS/upscale_multiplier", "Resolution / performance",
   "Sets the internal resolution used for 3D rendering. Higher scales improve clarity but increase GPU load. Pre-rendered FMV resolution does not change."},
  {"EmuCore/GS/AspectRatio", "Display geometry",
   "Chooses the shape of the final game image. Auto follows the game (4:3, or 16:9 with a widescreen patch), 4:3 preserves the original PS2 display, and Stretch fills the screen by distorting the image."},
  {"EmuCore/GS/FMVAspectRatioSwitch", "Video display",
   "Overrides the aspect ratio used for pre-rendered movie sequences independently of gameplay. Leave it Off unless a game's FMV is shown with the wrong shape."},
  {"EmuCore/GS/VsyncEnable", "Frame pacing / latency",
   "Synchronizes presentation with the display to reduce tearing. It can add latency."},
  {"EmuCore/GS/SkipDuplicateFrames", "Performance / latency trade-off",
   "Avoids presenting unchanged frames in many 25/30 FPS games. The frame is still emulated; only the repeated present is skipped. It can free GPU time but may worsen pacing."},
  {"EmuCore/GS/GSSplitChoice", "GS multithreading",
   "Runs GS rendering on a second thread. It helps heavy rendering such as high upscaling; if a game shows graphics glitches, set it to Off. Automatic keeps it off."},
  {"EmuCore/GS/GSBackThreadUseCore3", "GS multithreading",
#ifdef __SWITCH2__
   "Moves the GS front thread to the console's spare CPU core (the last of the Switch 2's six) and gives the GS back thread the core it leaves, so each GS thread runs on a core of its own."},
#else
   "Moves the GS front thread to the console's spare CPU core (core 3) and gives the GS back thread the core it leaves, so each GS thread runs on a core of its own."},
#endif
  {"EmuCore/GS/GSBackThreadQueueVsync", "GS multithreading",
#ifdef __SWITCH2__
   "Lets the GS back thread present each frame itself (Drako3D). Turn it off if presentation stutters with GS multithreading on."},
#else
   "Lets the GS back thread present each frame itself (Deko3D). Turn it off if presentation stutters with GS multithreading on."},
#endif
  {"EmuCore/GS/filter", "Texture filtering",
   "Selects where bilinear filtering is used on PS2 textures. PS2 follows each game's request; Forced smooths more surfaces, while Nearest keeps hard pixel edges. Forced filtering can blur 2D sprites."},
  {"EmuCore/GS/MaxAnisotropy", "Texture filtering",
   "Improves texture clarity at steep viewing angles. Higher values add some GPU work and are most useful when rendering above native resolution."},
  {"EmuCore/GS/OsdShowFPS", "Performance display",
   "Shows the emulated frame rate while a game is running."},
  {"EmuCore/GS/OsdShowSpeed", "Performance display",
   "Shows the emulation speed as a percentage of full speed."},
  {"EmuCore/GS/OsdShowCPU", "Performance display",
   "Shows the load of the emulation threads (EE, GS, VU) on the CPU."},
  {"EmuCore/GS/OsdShowGPU", "Performance display",
   "Shows the time the GPU spends on each frame."},
  {"EmuCore/GS/OsdShowResolution", "Performance display",
   "Shows the internal rendering resolution."},
  {"EmuCore/GS/OsdMessagesPos", "On-screen display",
   "Places the emulator's status and warning messages on the screen, or hides them."},
  {"EmuCore/EnableWideScreenPatches", "Game patches",
   "Applies widescreen patches from the bundled patch database when one exists for the game. Combine with an Auto or 16:9 aspect ratio."},
  {"EmuCore/EnableNoInterlacingPatches", "Game patches",
   "Applies patches that remove interlacing for games that have one, giving a sharper, steadier image without deinterlacing."},
  {"EmuCore/GS/accurate_blending_unit", "Rendering accuracy",
   "Controls how exactly PS2 blending is emulated. Higher levels fix effects in more games but cost GPU time; Basic is the recommended default."},
  {"EmuCore/GS/deinterlace_mode", "Video display",
   "Chooses how interlaced output is combined. Automatic picks a mode per game; Off shows the raw fields."},
  {"EmuCore/GS/dithering_ps2", "Rendering accuracy",
   "Emulates the PS2's color dithering. Unscaled keeps the original pattern size at higher resolutions; Off removes the pattern."},
  {"EmuCore/GS/TriFilter", "Texture filtering",
   "Controls trilinear filtering between mipmap levels. Automatic uses it where games ask for it."},
  {"EmuCore/GS/hw_mipmap", "Rendering accuracy",
   "Emulates PS2 mipmaps on the GPU. Some games show wrong textures without it; turning it off saves GPU time."},
  {"EmuCore/GS/texture_preloading", "Performance",
   "Uploads whole textures at once instead of only the used areas. Full is usually fastest; lower it if a game runs out of GPU memory."},
  {"EmuCore/GS/paltex", "Rendering",
   "Converts paletted textures on the GPU. It can reduce CPU work but breaks some games."},
  {"EmuCore/GS/pcrtc_antiblur", "Video display",
   "Removes the blur some games apply to their output image."},
  {"EmuCore/GS/fxaa", "Post-processing",
   "Applies FXAA anti-aliasing to the final image."},
  {"EmuCore/GS/CASMode", "Post-processing",
   "AMD FidelityFX Contrast Adaptive Sharpening. Sharpen only keeps the resolution; Sharpen + upscale also scales the image."},
  {"EmuCore/GS/CASSharpness", "Post-processing",
   "Sets how strong the CAS sharpening is."},
  {"EmuCore/GS/ShadeBoost", "Post-processing",
   "Enables brightness, contrast and saturation adjustment of the final image."},
  {"EmuCore/GS/LoadTextureReplacements", "Custom textures",
   "Loads replacement textures from the textures folder of the data root."},
  {"EmuCore/GS/LoadTextureReplacementsAsync", "Custom textures",
   "Loads replacement textures in the background to avoid stutter; they may appear a moment later."},
  {"EmuCore/GS/HWDownloadMode", "Rendering accuracy",
   "Controls how GPU results are read back for the emulated CPU. Accurate is safest; Accurate, full downloads whole targets, which can mean fewer readbacks. Asynchronous (experimental) reads back a frame late. The others are faster but break effects in some games."},
  {"SPU2/Output/StandardVolume", "Audio",
   "Sets the output volume of the emulated sound."},
  {"SPU2/Output/SyncMode", "Audio",
   "TimeStretch keeps sound smooth when the game runs below full speed. Off plays sound as produced."},
  {"SPU2/Output/BufferMS", "Audio latency",
   "Sets how much sound is buffered. Larger buffers absorb uneven performance; smaller ones lower the delay."},
  {"SPU2/Output/OutputLatencyMS", "Audio latency",
   "Sets the output device's latency target."},
  {"EmuCore/Speedhacks/EECycleRate", "Performance",
   "Underclocks (below 100%) or overclocks the emulated Emotion Engine. Underclocking saves CPU time in heavy games but can slow them down."},
  {"EmuCore/Speedhacks/EECycleSkip", "Performance",
   "Skips EE cycles to reduce CPU load. It can cause slowdowns or glitches."},
  {"EmuCore/EnableFastBoot", "Boot",
   "Skips the PS2 BIOS intro and boots the game directly."},
  {BOOT_ELF_KEY, "Boot",
   "Boots this ELF instead of the one on the disc, with the game's disc image still inserted: the way mods such as Persona 3 FES's are played. .elf files are listed, and files named like a disc's (SLUS_216.21). Y clears it."},
  {"EmuCore/HostFs", "Boot",
   "Lets the game read and write files in the folder of its boot ELF through the PS2's host: device. Mods that load their files from beside the ELF need it. With no boot ELF, host: is the folder of the disc image."},
  {"EmuCore/Speedhacks/VU1ThreadChoice", "Performance",
   "Runs VU1 on its own thread (MTVU). A large speedup in most games. Automatic turns it on, except for the games the game database turns it off for."},
  {"EmuCore/Speedhacks/IOPThreadChoice", "Performance",
   "Runs the IOP, the PS2's input/output processor, on its own thread. Automatic turns it on only for the games the game database lists it for."},
  {"EmuCore/Speedhacks/vu1Instant", "Performance",
   "Runs VU1 programs immediately. Faster; turn it off only for a game that needs it."},
  {"EmuCore/Speedhacks/vuFlagHack", "Performance",
   "Updates VU status flags only when they are read. Safe for most games."},
  {"EmuCore/Speedhacks/fastCDVD", "Performance",
   "Speeds up disc reads. Shortens loading, but some games break with it."},
  {"EmuCore/GS/SyncToHostRefreshRate", "Frame pacing",
   "Adjusts the emulation speed slightly to match the display's refresh rate."},
  {"EmuCore/EnablePatches", "Game patches",
   "Applies the bundled game fixes and patches from the patch database."},
  {"EmuCore/EnableCheats", "Cheats",
   "Loads cheat files (.pnach) from the cheats folder of the data root. Pick the codes in game: L + R + Plus, then Cheats and patches. The choice is kept for each game."},
  {"EmuCore/CPU/FPU.Roundmode", "EE floating point",
   "Sets the EE FPU rounding mode. Keep Chop / Zero unless a game needs another."},
  {"Wrapper/EEClampMode", "EE floating point",
   "Sets how out-of-range EE float values are clamped. Higher modes fix some games but are slower."},
  {"EmuCore/CPU/Recompiler/EnableEE", "Recompiler",
   "Runs EE code with the ARM64 recompiler. Off uses the interpreter, which is far slower."},
  {"EmuCore/Speedhacks/WaitLoop", "Performance",
   "Detects idle loops and skips them."},
  {"EmuCore/Speedhacks/IntcStat", "Performance",
   "Detects spinning on the interrupt status and skips ahead."},
  {"EmuCore/CPU/VU0.Roundmode", "VU floating point", "Sets the VU0 rounding mode."},
  {"Wrapper/VU0ClampMode", "VU floating point", "Sets how out-of-range VU0 float values are clamped."},
  {"EmuCore/CPU/Recompiler/EnableVU0", "Recompiler", "Runs VU0 code with the recompiler."},
  {"EmuCore/CPU/VU1.Roundmode", "VU floating point", "Sets the VU1 rounding mode."},
  {"Wrapper/VU1ClampMode", "VU floating point", "Sets how out-of-range VU1 float values are clamped."},
  {"EmuCore/CPU/Recompiler/EnableVU1", "Recompiler", "Runs VU1 code with the recompiler."},
  {"EmuCore/CPU/Recompiler/EnableIOP", "Recompiler", "Runs IOP code with the recompiler."},
  {"EmuCore/EnableGameFixes", "Game fixes",
   "Applies the per-game fixes from the bundled GameIndex automatically."},
  {"Framerate/NominalScalar", "Frame rate", "Sets the normal emulation speed target."},
  {"EmuCore/GS/FramerateNTSC", "Video timing",
   "Sets the NTSC video rate. Changing it alters game timing."},
  {"EmuCore/GS/FrameratePAL", "Video timing",
   "Sets the PAL video rate. Changing it alters game timing."},
  {"Pad2/Type", "Controllers",
   "Plugs a DualShock 2 into the PS2's second controller port, for local multiplayer. The second Switch controller drives it."},
  {"Wrapper/Theme", "Launcher appearance",
   "Changes the launcher background and visual style. It does not affect gameplay rendering or performance inside the emulator."},
  {"Wrapper/StartPage", "Library layout",
   "Chooses the tab the launcher opens on. The game you played last is selected."},
  {"Wrapper/GridColumns", "Library layout",
   "Sets how many game covers appear across each library row. More columns make each cover smaller."},
  {"Wrapper/GridRows", "Library layout",
   "Sets how many cover rows appear on one library page. More rows make each cover smaller."},
  {"Wrapper/ShowGameTitles", "Library layout",
   "Shows or hides game names below their covers in the launcher library."},
  {"Wrapper/ShowRegionFlags", "Library layout",
   "Shows or hides the region flag in the top-left corner of each game cover."},
  {"Wrapper/ShowCustomSettingsBadges", "Library layout",
   "Shows or hides the square badge on games that have per-game settings. The settings themselves are not changed."},
  {"Wrapper/UiAnimations", "Launcher appearance",
   "Enables launcher transitions, moving selection highlights, and animated theme effects."},
  {"Wrapper/UiSounds", "Launcher audio",
   "Enables navigation, confirmation, and back sound effects in the launcher."},
  {"Wrapper/CheckUpdatesAtBoot", "Launcher updates",
   "Checks the latest published ARMSX2-nx GitHub release in the background when the launcher opens. Turn it off to check only from the launcher settings screen."},
};

struct SettingHelpInfo {
  const char *kind;
  std::string text;
};

static const char *settingsScreenDescription(int screen);

static SettingHelpInfo settingHelpFor(const Opt &option) {
  if(option.key)
    for(const SettingHelpEntry &entry:SETTING_HELP)
      if(!strcmp(entry.key,option.key)) return {entry.kind,entry.text};
  if(option.type==OT_SUBMENU) return {"Settings group",settingsScreenDescription(option.sub)};
  if(option.type==OT_STATUS)
    return {"Required component","Shows whether the Lossless Scaling frame-generation library is installed. LSFG cannot be "
                                 "enabled until Lossless.dll is copied to sdmc:/config/lsfg/."};
  return {"Setting","Changes this launcher or emulator option. Use the default value when troubleshooting an unexpected game-specific problem."};
}

static void commitAll() {
  for (int s = 0; s < SCR_COUNT; s++)
    for (int i = 0; i < g_screens[s].n; i++) {
      const Opt &o = g_screens[s].opts[i];
      if (o.key && (o.type == OT_CHOICE || o.type == OT_RANGE || o.type == OT_SCALED_RANGE)) {
        std::string v = iniGet(o.key, o.def);
        iniSet(o.key, v.c_str());
      }
    }
}

static SDL_Window   *g_win = nullptr;
static SDL_Renderer *g_ren = nullptr;
// The system font, opened at the sizes the pages use.
static PlFontData g_fontData{};
static std::map<int, TTF_Font*> g_fonts;
static PlSharedFontType g_loadedFontType = PlSharedFontType_Total;
static SDL_Texture  *g_logo = nullptr;
// The UI is laid out in a fixed 1280x720 logical space; SDL scales it to the
// real output size so docked mode is the same layout, just sharper.
static int SW = 1280, SH = 720;
static int g_outputW = 1280, g_outputH = 720;
static float g_uiScale = 1.0f;    // output pixels per logical unit
static float g_fontScale = 1.0f;  // scale the currently-loaded fonts were opened at
static bool g_presentVsync = false;

// Layout uses 720p coordinates; text textures retain the output resolution.
static int fontMetric(int pixels){ return (int)std::ceil(pixels/g_fontScale); }

static void configureLauncherScale(){
  SW=1280; SH=720;
  if(g_outputW<1) g_outputW=1280;
  if(g_outputH<1) g_outputH=720;
  g_uiScale=std::min(g_outputW/1280.0f,g_outputH/720.0f);
  ui::SetOutput((float)SW,(float)SH,g_uiScale);
  if(!g_ren) return;
  SDL_RenderSetViewport(g_ren,nullptr);
  SDL_RenderSetScale(g_ren,g_uiScale,g_uiScale);
}
static bool g_romfsReady = false;
static bool g_sdlReady = false;
static bool g_ttfReady = false;
static bool g_imgReady = false;
static bool g_plReady = false;
static bool g_griddbReady = false;
static bool g_storageSocketReady = false;
static std::string g_updateNoticeTag;
static std::string g_updateNotifiedTag;
static Uint32 g_updateNoticeUntil = 0;

enum class LauncherTheme { PS2, Classic };
static LauncherTheme g_launcherTheme = LauncherTheme::PS2;
static bool g_uiAnimations = true;
static bool g_showGameTitles = true;
static bool g_showRegionFlags = true;
static bool g_showCustomSettingsBadges = true;
static int g_gridColumns = 6;
static int g_gridRows = 2;
static SDL_Texture *g_glowTexture = nullptr;
// Footer hit boxes live here (not next to drawFooterHints) so clearUiBackground()
// can drop them at the top of every frame: a screen that draws no footer of its
// own must never inherit the previous screen's tap targets.
static std::vector<std::pair<SDL_FRect,int>> g_footHits;
static Uint32 g_fxT = 0;

static constexpr SDL_Color COL_BG = { 8, 12, 24, 255 };

static void fillRect(int x,int y,int w,int h, SDL_Color c){ ui::Fill({(float)x,(float)y,(float)w,(float)h},c); }
struct TextKey {
  TTF_Font *font;
  Uint32 color;
  std::string text;
  bool operator==(const TextKey &other) const {
    return font == other.font && color == other.color && text == other.text;
  }
};

struct TextKeyHash {
  size_t operator()(const TextKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    hash ^= std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    hash ^= std::hash<Uint32>{}(key.color) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct TextEntry {
  SDL_Texture *texture;
  float width;
  float height;
  size_t bytes;
  Uint64 use;
};

struct MetricKey {
  TTF_Font *font;
  std::string text;
  bool operator==(const MetricKey &other) const { return font == other.font && text == other.text; }
};

struct MetricKeyHash {
  size_t operator()(const MetricKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    return hash ^ (std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2));
  }
};

struct MetricEntry { int width; Uint64 use; };

static std::unordered_map<TextKey, TextEntry, TextKeyHash> g_textCache;
static std::unordered_map<MetricKey, MetricEntry, MetricKeyHash> g_metricCache;
static size_t g_textCacheBytes = 0;
static Uint64 g_textUseSerial = 0;
static constexpr size_t TEXT_CACHE_LIMIT = 512;
static constexpr size_t TEXT_CACHE_BYTES = 12 * 1024 * 1024;
static constexpr size_t METRIC_CACHE_LIMIT = 2048;

static Uint32 packColor(SDL_Color color) {
  return (Uint32)color.r | ((Uint32)color.g << 8) | ((Uint32)color.b << 16) | ((Uint32)color.a << 24);
}

static void rememberTextMetric(TTF_Font *font, const std::string &text, int width) {
  MetricKey key{font, text};
  auto found = g_metricCache.find(key);
  if (found != g_metricCache.end()) {
    found->second.width = width;
    found->second.use = ++g_textUseSerial;
    return;
  }
  if (g_metricCache.size() >= METRIC_CACHE_LIMIT) {
    auto victim = g_metricCache.begin();
    for (auto it = std::next(g_metricCache.begin()); it != g_metricCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    g_metricCache.erase(victim);
  }
  g_metricCache.emplace(std::move(key), MetricEntry{width, ++g_textUseSerial});
}

static void evictTextEntries(size_t incomingBytes) {
  while (!g_textCache.empty() &&
         (g_textCache.size() >= TEXT_CACHE_LIMIT || g_textCacheBytes > TEXT_CACHE_BYTES - incomingBytes)) {
    auto victim = g_textCache.begin();
    for (auto it = std::next(g_textCache.begin()); it != g_textCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    SDL_DestroyTexture(victim->second.texture);
    g_textCacheBytes -= victim->second.bytes;
    g_textCache.erase(victim);
  }
}

static void clearTextCaches() {
  for (auto &entry : g_textCache) SDL_DestroyTexture(entry.second.texture);
  g_textCache.clear();
  g_metricCache.clear();
  g_textCacheBytes = 0;
  g_textUseSerial = 0;
}

static PlSharedFontType launcherFontType()
{
  const std::string_view code = g_localization.ResolvedCode();
  if (code == "zh-Hans") return PlSharedFontType_ChineseSimplified;
  if (code == "zh-Hant") return PlSharedFontType_ChineseTraditional;
  return PlSharedFontType_Standard;
}

static TTF_Font *fontAt(int size)
{
  auto [font, added] = g_fonts.try_emplace(size, nullptr);
  if (added && g_fontData.address)
    if (SDL_RWops *data = SDL_RWFromConstMem(g_fontData.address, (int)g_fontData.size))
      font->second = TTF_OpenFontRW(data, 1, (int)std::lround(size * g_fontScale));
  return font->second;
}

static void closeLauncherFonts()
{
  clearTextCaches();
  for (auto &[size, font] : g_fonts) if (font) TTF_CloseFont(font);
  g_fonts.clear();
}

// Fonts are opened at the real output resolution and measured back in logical
// units, so docked mode gets crisp glyphs with an identical layout.
static bool reloadLauncherFonts()
{
  if (!g_plReady || !g_ttfReady) return false;
  const PlSharedFontType requestedType = launcherFontType();
  if (g_loadedFontType == requestedType && g_fontScale == g_uiScale) return true;

  PlFontData fontData{};
  if (R_FAILED(plGetSharedFontByType(&fontData, requestedType)) ||
      !fontData.address || !fontData.size || fontData.size > INT_MAX)
    return false;

  closeLauncherFonts();
  g_fontData = fontData;
  g_fontScale = g_uiScale;
  g_loadedFontType = requestedType;
  ui::SetOutput((float)SW, (float)SH, g_uiScale);
  return fontAt(20) != nullptr;
}

// Docking or undocking changes the renderer output size while the launcher is
// running. Re-establish the 1280x720 logical space at the new scale and reopen
// the fonts at the new resolution; the layout is unchanged, only sharper.
static void refreshLauncherDisplayScale()
{
  if (!g_ren) return;
  int width = 0, height = 0;
  if (SDL_GetRendererOutputSize(g_ren, &width, &height) != 0 || width < 1 || height < 1) return;
  if (width == g_outputW && height == g_outputH) return;
  g_outputW = width;
  g_outputH = height;
  configureLauncherScale();
  // reloadLauncherFonts() clears the text caches itself when it reopens them.
  if (g_fontScale != g_uiScale && !reloadLauncherFonts()) clearTextCaches();
}

static bool setLauncherLanguage(std::string_view preference)
{
  const std::string previous(g_localization.Preference());
  g_localization.SetLanguage(preference);
  if (g_plReady && !reloadLauncherFonts())
  {
    g_localization.SetLanguage(previous);
    return false;
  }
  clearTextCaches();
  return true;
}

static void applyLauncherAppearance() {
  LauncherTheme previous = g_launcherTheme;
  const char *theme = storeGet(g_global, "Wrapper/Theme", "animated");
  g_launcherTheme = !strcmp(theme, "classic") ? LauncherTheme::Classic : LauncherTheme::PS2;
  normalizeLauncherTheme(g_global);
  g_uiAnimations = strcmp(storeGet(g_global, "Wrapper/UiAnimations", "true"), "false") != 0;
  g_showGameTitles = strcmp(storeGet(g_global, "Wrapper/ShowGameTitles", "true"), "false") != 0;
  g_showRegionFlags = strcmp(storeGet(g_global, "Wrapper/ShowRegionFlags", "true"), "false") != 0;
  g_showCustomSettingsBadges =
      strcmp(storeGet(g_global, "Wrapper/ShowCustomSettingsBadges", "true"), "false") != 0;
  g_gridColumns = std::max(3, std::min(8, atoi(storeGet(g_global, "Wrapper/GridColumns", "6"))));
  g_gridRows = std::max(1, std::min(3, atoi(storeGet(g_global, "Wrapper/GridRows", "2"))));

  ui::SetAnimations(g_uiAnimations);
  if (previous != g_launcherTheme && g_ren)
    clearTextCaches();
}

static void ensureGlowTexture() {
  if (g_glowTexture || !g_ren) return;
  constexpr int size=256;
  SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormat(0,size,size,32,SDL_PIXELFORMAT_RGBA32);
  if(!surface) return;
  if(SDL_LockSurface(surface)==0){
    for(int y=0;y<size;y++){
      auto *row=(Uint32*)((Uint8*)surface->pixels+y*surface->pitch);
      for(int x=0;x<size;x++){
        float dx=(x-(size-1)*0.5f)/(size*0.5f),dy=(y-(size-1)*0.5f)/(size*0.5f);
        float distance=sqrtf(dx*dx+dy*dy);
        float strength=distance>=1.f?0.f:1.f-distance;
        Uint8 alpha=(Uint8)(255.f*strength*strength);
        row[x]=SDL_MapRGBA(surface->format,255,255,255,alpha);
      }
    }
    SDL_UnlockSurface(surface);
    g_glowTexture=SDL_CreateTextureFromSurface(g_ren,surface);
    if(g_glowTexture) SDL_SetTextureBlendMode(g_glowTexture,SDL_BLENDMODE_BLEND);
  }
  SDL_FreeSurface(surface);
}

static bool hasAnimatedBackground() {
  return g_launcherTheme==LauncherTheme::PS2;
}

static void drawGlow(float x,float y,float radius,Uint8 red,Uint8 green,Uint8 blue,Uint8 alpha) {
  int diameter=(int)(SH*radius);
  SDL_Rect destination={(int)(SW*x)-diameter/2,(int)(SH*y)-diameter/2,diameter,diameter};
  SDL_SetTextureColorMod(g_glowTexture,red,green,blue);
  SDL_SetTextureAlphaMod(g_glowTexture,alpha);
  SDL_RenderCopy(g_ren,g_glowTexture,nullptr,&destination);
}

static void drawBackgroundParticles(float time,SDL_Color color,int count,float speed) {
  for(int i=0;i<count;i++){
    float travel=fmodf(i*0.371f+time*speed*(0.65f+(i%5)*0.11f),1.12f)-0.06f;
    float y=fmodf(i*0.217f+0.11f*sinf(time*0.29f+i*1.73f),1.f);
    float pulse=0.45f+0.55f*sinf(time*(0.9f+(i%4)*0.17f)+i);
    Uint8 alpha=(Uint8)(color.a*(0.55f+0.45f*pulse));
    int size=(i%9==0)?3:2;
    fillRect((int)(travel*SW),(int)(y*SH),size,size,(SDL_Color){color.r,color.g,color.b,alpha});
  }
}

static void drawClassicBackground();

static void drawGradient(const SDL_Rect &rect,SDL_Color first,SDL_Color last,bool horizontal=false){
  const float x=(float)rect.x,y=(float)rect.y,w=(float)rect.w,h=(float)rect.h;
  const SDL_Vertex vertices[]={{{x,y},first,{0,0}},{{x+w,y},horizontal?last:first,{0,0}},
    {{x,y+h},horizontal?first:last,{0,0}},{{x+w,y+h},last,{0,0}}};
  const int indices[]={0,1,2,2,1,3};
  SDL_RenderGeometry(g_ren,nullptr,vertices,4,indices,6);
}

static void clearUiBackground() {
  // Every frame starts with no live footer tap targets; only the screens that
  // actually draw a footer this frame register any.
  g_footHits.clear();
  SDL_RenderSetClipRect(g_ren,nullptr);
  SDL_SetRenderDrawColor(g_ren,COL_BG.r,COL_BG.g,COL_BG.b,255);
  SDL_RenderClear(g_ren);
  if(g_launcherTheme==LauncherTheme::Classic){ drawClassicBackground(); return; }
  ensureGlowTexture();
  float time=g_uiAnimations?SDL_GetTicks()/1000.f:0.f;
  if(!g_glowTexture) return;
  drawGlow(0.10f+0.13f*sinf(time*0.43f),0.20f+0.11f*cosf(time*0.37f),0.90f,45,140,255,128);
  drawGlow(0.84f+0.12f*cosf(time*0.34f),0.34f+0.10f*sinf(time*0.41f),0.78f,154,75,255,112);
  drawGlow(0.54f+0.10f*sinf(time*0.29f),0.91f+0.06f*cosf(time*0.33f),0.94f,0,210,190,94);
  drawGlow(0.42f+0.08f*cosf(time*0.25f),0.48f+0.09f*sinf(time*0.31f),0.58f,64,125,255,67);
  drawBackgroundParticles(time,(SDL_Color){182,224,255,88},28,0.011f);
  SDL_SetTextureColorMod(g_glowTexture,255,255,255);
  SDL_SetTextureAlphaMod(g_glowTexture,255);
}

static void drawText(float x,float y,const char*s,int size,SDL_Color c){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return;
  TextKey key{f,packColor(c),s};
  auto found=g_textCache.find(key);
  if(found!=g_textCache.end()){
    found->second.use=++g_textUseSerial;
    SDL_FRect d={x,y,found->second.width,found->second.height};
    SDL_RenderCopyF(g_ren,found->second.texture,nullptr,&d);
    return;
  }
  SDL_Surface*sf=TTF_RenderUTF8_Blended(f,s,c); if(!sf) return;
  SDL_Texture*t=SDL_CreateTextureFromSurface(g_ren,sf);
  const size_t bytes=(size_t)sf->w*(size_t)sf->h*4;
  const float w=sf->w/g_fontScale,h=sf->h/g_fontScale; SDL_FreeSurface(sf);
  if(!t) return;
  rememberTextMetric(f,s,(int)std::ceil(w));
  if(bytes<=TEXT_CACHE_BYTES){
    evictTextEntries(bytes);
    TextEntry entry{t,w,h,bytes,++g_textUseSerial};
    auto inserted=g_textCache.emplace(std::move(key),entry);
    g_textCacheBytes+=bytes;
    SDL_FRect d={x,y,w,h}; SDL_RenderCopyF(g_ren,inserted.first->second.texture,nullptr,&d);
  } else {
    SDL_FRect d={x,y,w,h}; SDL_RenderCopyF(g_ren,t,nullptr,&d); SDL_DestroyTexture(t);
  }
}
static int textWidth(const char*s,int size){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return 0;
  MetricKey key{f,s}; auto found=g_metricCache.find(key);
  if(found!=g_metricCache.end()){ found->second.use=++g_textUseSerial; return found->second.width; }
  int w=0,h=0; if(TTF_SizeUTF8(f,s,&w,&h)!=0) return 0;
  w=fontMetric(w); rememberTextMetric(f,s,w); return w;
}
static int textHeight(int size){ TTF_Font *font=fontAt(size); return font?fontMetric(TTF_FontHeight(font)):0; }

static void downloadAllCovers();
static void toast(const char *msg);
static void toastStatic(const char *msg);
static std::string uiText(const char *text);
static void modalMessage(const char *title, const std::vector<std::string> &lines);
static void modalMessageStatic(const char *title,std::initializer_list<const char*> lines);
// danger is what Yes does, if that can't be undone. It's red, and isn't selected at first.
static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger=nullptr);
static bool confirmBoxStatic(const char *title,std::initializer_list<const char*> lines,const char *danger=nullptr);
static void runUpdateScreen();
static std::string installedReleaseTag();
static void pollUpdateNotification();
static void drawUpdateNotification();

// What popups are drawn over: the page that opened them, without its hints.
static std::function<void()> g_page;
struct PageScope {
  explicit PageScope(std::function<void()> draw) : previous(std::exchange(g_page,std::move(draw))) {}
  ~PageScope(){ g_page=std::move(previous); }
  PageScope(const PageScope&)=delete;
  PageScope &operator=(const PageScope&)=delete;
  std::function<void()> previous;
};

// The settings while they're open: their categories, beside the page of the selected one.
struct Rail {
  std::vector<ui::Category> categories;   // with their English names, as the detail
  std::string detail;
  std::function<void(int)> info;
  int selected=0;
  bool focused=true;   // the categories have the cursor, and not the page
  int depth=0;         // how many pages are open in the category
  int jump=-1;         // the category to show next
  bool left=false;     // the settings close
};
static Rail *g_rail=nullptr;
static bool railLeaving(){ return g_rail&&(g_rail->jump>=0||g_rail->left); }
// A page that can be open in the settings.
struct SettingsPage {
  SettingsPage(){ if(g_rail) ++g_rail->depth; }
  ~SettingsPage(){ if(g_rail) --g_rail->depth; }
  SettingsPage(const SettingsPage&)=delete;
  SettingsPage &operator=(const SettingsPage&)=delete;
};

static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,
                    bool localizeChoices=false);
static void beginScreenFx();
static void drawFadeIn();
static void waitForNextFrame(bool forceAnimation=false);
static SDL_FRect pagePanel();
static SDL_FRect drawPageFrame(const std::string &title,const std::string &detail={},const std::string &context={});
static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect=false);
static bool g_rescanAfterSettings = false;
static SDL_Texture *g_flag[4] = { nullptr, nullptr, nullptr, nullptr };
static void fillCircle(int cx,int cy,int r,SDL_Color c){
  SDL_SetRenderDrawColor(g_ren,c.r,c.g,c.b,c.a);
  for(int dy=-r;dy<=r;dy++){ int dx=(int)(sqrt((double)(r*r-dy*dy))+0.5); SDL_RenderDrawLine(g_ren,cx-dx,cy+dy,cx+dx,cy+dy); }
}
static SDL_Texture *makeFlagTex(int region,int W,int H){
  SDL_Texture *t=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA8888,SDL_TEXTUREACCESS_TARGET,W,H);
  if(!t) return nullptr;
  SDL_SetTextureBlendMode(t,SDL_BLENDMODE_BLEND);
  SDL_Texture *previous=SDL_GetRenderTarget(g_ren);
  float scaleX=1.0f,scaleY=1.0f; SDL_RenderGetScale(g_ren,&scaleX,&scaleY);
  SDL_SetRenderTarget(g_ren,t);
  SDL_RenderSetScale(g_ren,1.0f,1.0f);
  SDL_SetRenderDrawColor(g_ren,0,0,0,0); SDL_RenderClear(g_ren);
  if(region==3){
    fillRect(0,0,W,H,(SDL_Color){245,245,245,255});
    fillCircle(W/2,H/2,H*30/100,(SDL_Color){188,0,45,255});
  } else if(region==1){
    for(int i=0;i<7;i++) fillRect(0,i*H/7,W,H/7+1,(i%2)?(SDL_Color){235,235,235,255}:(SDL_Color){178,34,52,255});
    fillRect(0,0,W*2/5,(H*4)/7,(SDL_Color){45,50,110,255});
    for(int ry=0;ry<2;ry++)for(int cc=0;cc<3;cc++) fillRect(5+cc*(W*2/5-8)/3,4+ry*8,2,2,(SDL_Color){255,255,255,255});
  } else if(region==2){
    fillRect(0,0,W,H,(SDL_Color){0,51,153,255});
    for(int i=0;i<12;i++){ double a=i*6.28318/12.0; int sx=W/2+(int)(cos(a)*W*0.30), sy=H/2+(int)(sin(a)*H*0.32);
      fillRect(sx-1,sy-1,2,2,(SDL_Color){255,204,0,255}); }
  }
  SDL_SetRenderTarget(g_ren,previous);
  SDL_RenderSetScale(g_ren,scaleX,scaleY);
  return t;
}
static void makeFlags(){ g_flag[1]=makeFlagTex(1,36,24); g_flag[2]=makeFlagTex(2,36,24); g_flag[3]=makeFlagTex(3,36,24); }

struct FootItem { const char *button; const char *label; };

static std::string g_toastMessage;
static Uint32 g_toastUntil=0;

static bool toastVisible(){
  return !g_toastMessage.empty()&&!SDL_TICKS_PASSED(SDL_GetTicks(),g_toastUntil);
}

static void drawToastOverlay(){
  if(!toastVisible()){
    if(!g_toastMessage.empty())g_toastMessage.clear();
    return;
  }
  const float width=std::min(SW-160.f,ui::TextWidth(g_toastMessage,20)+64);
  const SDL_FRect box{(SW-width)/2,SH-ui::FOOTER_HEIGHT-74,width,56};
  ui::Shadow(box,28);
  ui::Round(box,28,ui::POPUP);
  ui::Line({box.x+32,box.y,box.w-62,box.h},g_toastMessage,20,ui::INK,0,true);
}
static void presentUiNow(){
  drawToastOverlay();
  SDL_RenderPresent(g_ren);
}

// Keep every presentation path consistent: launcher-owned nonblocking overlays
// are composited immediately before SDL presents the frame.
#define SDL_RenderPresent(renderer) presentUiNow()

// Returns where the hints can start.
static float drawLauncherMark(){
  int w=0,h=0;
  if(!g_logo||SDL_QueryTexture(g_logo,nullptr,nullptr,&w,&h)!=0||h<1) return ui::Margin();
  const SDL_FRect rect{ui::Margin()-8,SH-76.f,w*60.f/h,60};
  SDL_RenderCopyF(g_ren,g_logo,nullptr,&rect);
  return rect.x+rect.w+24;
}

static void drawFooterHints(const std::vector<FootItem> &items){
  std::vector<ui::Hint> hints;
  for(const FootItem &item:items) hints.push_back({item.button,tr(item.label)});
  const auto boxes=ui::DrawHints(hints,drawLauncherMark(),SH-34.f);
  g_footHits.clear();
  for(size_t index=0;index<items.size();index++){
    const std::string_view button=items[index].button;
    const int pressed=button=="A"?(int)BTN_CONFIRM:button=="B"?(int)BTN_CANCEL:button=="X"?(int)BTN_X:
                      button=="Y"?(int)BTN_Y:button=="+"?(int)SDL_CONTROLLER_BUTTON_START:
                      button=="-"?(int)SDL_CONTROLLER_BUTTON_BACK:-1;
    if(pressed>=0) g_footHits.push_back({boxes[index],pressed});
  }
}

// Every footer hint doubles as a touch target: tapping one synthesises the
// controller button it stands for, so no screen needs its own tap plumbing.
static bool pressFooterButton(int x,int y){
  for(const auto &[box,button]:g_footHits){
    if(!ui::Contains(box,(float)x,(float)y)) continue;
    SDL_Event press{}; press.type=SDL_CONTROLLERBUTTONDOWN;
    press.cbutton.button=(Uint8)button;
    return SDL_PushEvent(&press)==1;
  }
  return false;
}
enum TouchKind { TOUCH_NONE, TOUCH_TAP, TOUCH_SWIPE_L, TOUCH_SWIPE_R, TOUCH_SCROLL_UP, TOUCH_SCROLL_DOWN };
struct TouchG {
  bool active=false, vertical=false;
  SDL_FingerID fid=0;
  float x0=0,y0=0,lastY=0;
  Uint32 t0=0;
};
static TouchG g_touch;
static int g_touchScrollSteps=1;
static TouchKind touchFeed(const SDL_Event &e,int *ox,int *oy){
  const int TAP_MOVE=26, SWIPE_DX=90, SCROLL_STEP=30; const Uint32 TAP_MS=400;
  if(e.type==SDL_FINGERDOWN){
    if(g_touch.active && SDL_GetTicks()-g_touch.t0 < 2000) return TOUCH_NONE;
    g_touch.active=true; g_touch.vertical=false; g_touch.fid=e.tfinger.fingerId;
    g_touch.x0=e.tfinger.x*SW; g_touch.y0=e.tfinger.y*SH; g_touch.lastY=g_touch.y0; g_touch.t0=SDL_GetTicks();
  } else if(e.type==SDL_FINGERMOTION && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    float ux=e.tfinger.x*SW, uy=e.tfinger.y*SH, dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    if(!g_touch.vertical && fabsf(dy)>TAP_MOVE && fabsf(dy)>fabsf(dx)*1.15f) g_touch.vertical=true;
    if(g_touch.vertical){
      float step=uy-g_touch.lastY;
      if(fabsf(step)>=SCROLL_STEP){
        g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(step)/SCROLL_STEP)));
        g_touch.lastY=uy;
        if(ox) *ox=(int)ux;
        if(oy) *oy=(int)uy;
        return step<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
      }
    }
  } else if(e.type==SDL_FINGERUP && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    g_touch.active=false;
    float ux=e.tfinger.x*SW, uy=e.tfinger.y*SH, dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    Uint32 dt=SDL_GetTicks()-g_touch.t0;
    if(ox) *ox=(int)ux;
    if(oy) *oy=(int)uy;
    if(g_touch.vertical || (fabsf(dy)>=55 && fabsf(dy)>fabsf(dx)*1.15f)){
      float remaining=uy-g_touch.lastY;
      if(fabsf(remaining)<18 && g_touch.vertical) return TOUCH_NONE;
      g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(g_touch.vertical?remaining:dy)/SCROLL_STEP)));
      return (g_touch.vertical?remaining:dy)<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
    }
    if(fabsf(dx)>=SWIPE_DX && fabsf(dx)>fabsf(dy)*1.5f) return dx<0?TOUCH_SWIPE_L:TOUCH_SWIPE_R;
    if(fabsf(dx)<=TAP_MOVE && fabsf(dy)<=TAP_MOVE && dt<=TAP_MS)
      return pressFooterButton((int)ux,(int)uy)?TOUCH_NONE:TOUCH_TAP;
  }
  return TOUCH_NONE;
}

static bool touchScrollList(TouchKind kind,int &sel,int &top,int count,int visible){
  if((kind!=TOUCH_SCROLL_UP && kind!=TOUCH_SCROLL_DOWN) || count<=0) return false;
  const int previous=sel;
  int delta=(kind==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
  sel=std::max(0,std::min(count-1,sel+delta));
  if(sel<top) top=sel;
  if(sel>=top+visible) top=sel-visible+1;
  if(top<0) top=0;
  if(sel!=previous) uiAudioPlay(UiSound::Navigate);
  return true;
}

static bool g_stickXLatched=false, g_stickYLatched=false;
static char stickNav(const SDL_Event &e){
  const int TH=18000, DZ=8000;
  if(e.type!=SDL_CONTROLLERAXISMOTION) return 0;
  if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTX){
    if(!g_stickXLatched && e.caxis.value<-TH){ g_stickXLatched=true; return 'L'; }
    if(!g_stickXLatched && e.caxis.value> TH){ g_stickXLatched=true; return 'R'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickXLatched=false;
  } else if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTY){
    if(!g_stickYLatched && e.caxis.value<-TH){ g_stickYLatched=true; return 'U'; }
    if(!g_stickYLatched && e.caxis.value> TH){ g_stickYLatched=true; return 'D'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickYLatched=false;
  }
  return 0;
}
static void pumpStick(const SDL_Event &e){
  char n=stickNav(e); if(!n) return;
  SDL_Event s; memset(&s,0,sizeof(s));
  s.type=SDL_CONTROLLERBUTTONDOWN;
  s.cbutton.button = n=='U'?SDL_CONTROLLER_BUTTON_DPAD_UP : n=='D'?SDL_CONTROLLER_BUTTON_DPAD_DOWN
                   : n=='L'?SDL_CONTROLLER_BUTTON_DPAD_LEFT : SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  SDL_PushEvent(&s);
}

static SDL_GameController *g_pad=nullptr;
static std::array<bool,2> g_libraryTriggers{};
static bool g_exitRequested=false;
static int g_navHeld=0;
static Uint32 g_navSince=0,g_navLast=0;
static std::deque<SDL_Event> g_waitedEvents;
static Uint32 g_interactionAnimationUntil=0;
static Uint32 g_nextFrameDeadline=0;
static void pumpCoverDecodeResults();
static void cancelQueuedCoverDecodes();
static void stopCoverDecodeWorker();

static void openController(int index) {
  if (!g_pad && index >= 0 && SDL_IsGameController(index))
    g_pad = SDL_GameControllerOpen(index);
}

static void closeController() {
  if (!g_pad) return;
  SDL_GameControllerClose(g_pad);
  g_pad = nullptr;
  g_stickXLatched = g_stickYLatched = false;
  g_libraryTriggers={};
  g_navHeld = 0;
  g_navSince = g_navLast = 0;
}

static bool beginUiFrame() {
  if (g_exitRequested) return false;
  if (!appletMainLoop()) {
    g_exitRequested = true;
    return false;
  }
  if(g_pad&&!SDL_GameControllerGetAttached(g_pad)) closeController();
  // Horizon does not always raise a window event when the console is docked or
  // undocked, so the output size is re-checked here as well; it is a no-op when
  // nothing changed.
  refreshLauncherDisplayScale();
  pumpCoverDecodeResults();
  ui::BeginFrame();
  return true;
}

static bool pollUiEvent(SDL_Event &event) {
  for (;;) {
    if(!g_waitedEvents.empty()){
      event=g_waitedEvents.front();
      g_waitedEvents.pop_front();
    } else if(!SDL_PollEvent(&event)) return false;
    if (event.type == SDL_QUIT) {
      g_exitRequested = true;
      continue;
    }
    if (event.type == SDL_WINDOWEVENT &&
        (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
         event.window.event == SDL_WINDOWEVENT_RESIZED)) {
      refreshLauncherDisplayScale();
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEADDED) {
      openController(event.cdevice.which);
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
      if (g_pad) {
        SDL_Joystick *joystick = SDL_GameControllerGetJoystick(g_pad);
        if (joystick && SDL_JoystickInstanceID(joystick) == event.cdevice.which)
          closeController();
      }
      continue;
    }
    if (event.type == SDL_CONTROLLERBUTTONDOWN) {
      switch (event.cbutton.button) {
        case BTN_CONFIRM: uiAudioPlay(UiSound::Confirm); break;
        case BTN_CANCEL: uiAudioPlay(UiSound::Back); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          uiAudioPlay(UiSound::Navigate); break;
        default: break;
      }
    }
    switch(event.type){
      case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP:
      case SDL_FINGERDOWN: case SDL_FINGERUP: case SDL_FINGERMOTION:
      case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION:
      case SDL_MOUSEWHEEL: case SDL_KEYDOWN: case SDL_KEYUP:
        g_interactionAnimationUntil=SDL_GetTicks()+220;
        break;
      default: break;
    }
    return true;
  }
}

// Animation other than the theme's background: fades, scrolling text, interaction, navigation, touch.
static bool frameNeedsForegroundAnimation()
{
  const Uint32 now=SDL_GetTicks();
  const bool fade=g_uiAnimations&&g_fxT&&now-g_fxT<180;
  const bool interaction=g_interactionAnimationUntil&&
                         !SDL_TICKS_PASSED(now,g_interactionAnimationUntil);
  return fade||ui::Moving()||interaction||g_navHeld||g_touch.active;
}

static bool frameNeedsAnimation()
{
  return (g_uiAnimations&&hasAnimatedBackground())||frameNeedsForegroundAnimation();
}

static void waitForNextFrame(bool forceAnimation)
{
  if(g_exitRequested) return;
  const bool animate=forceAnimation||frameNeedsAnimation();
  // Only the background moves: 30 FPS is enough for it (instead of the display's 120 Hz handheld).
  const bool backgroundOnly=animate&&!forceAnimation&&!frameNeedsForegroundAnimation();
  const Uint32 frameInterval=backgroundOnly?33:16;
  // The present already blocked on the display; do not sleep on top of it.
  if(animate&&g_presentVsync&&!backgroundOnly) return;
  if(!animate){
    g_nextFrameDeadline=0;
    for(;;){
      SDL_Event event{};
      const Uint32 before=SDL_GetTicks();
      int timeout=250;
      if(toastVisible())timeout=std::max(1,std::min(timeout,(int)(g_toastUntil-before)));
      if(SDL_WaitEventTimeout(&event,timeout)){
        g_waitedEvents.push_back(event);
        return;
      }
      if(!appletMainLoop()){
        g_exitRequested=true;
        return;
      }
      // The 250 ms timeout is only a Horizon lifecycle check. Keep waiting
      // without returning/redrawing unless a real UI deadline expired.
      if(!g_toastMessage.empty()&&!toastVisible())return;
    }
  }
  const Uint32 now=SDL_GetTicks();
  if(!g_nextFrameDeadline||SDL_TICKS_PASSED(now,g_nextFrameDeadline+64))
    g_nextFrameDeadline=now+frameInterval;
  int timeout=SDL_TICKS_PASSED(now,g_nextFrameDeadline)?0:(int)(g_nextFrameDeadline-now);
  SDL_Event event{};
  if(timeout>0&&SDL_WaitEventTimeout(&event,timeout))
    g_waitedEvents.push_back(event);
  const Uint32 after=SDL_GetTicks();
  do g_nextFrameDeadline+=frameInterval; while(SDL_TICKS_PASSED(after,g_nextFrameDeadline));
}

static void navRepeat(){
  if(!g_pad||!SDL_GameControllerGetAttached(g_pad)) return;
  const int TH=18000;
  int dir=0;
  if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_UP)   || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_UP;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_DOWN) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_DOWN;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_LEFT)  || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_LEFT;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  Uint32 now=SDL_GetTicks();
  if(dir!=g_navHeld){ g_navHeld=dir; g_navSince=now; g_navLast=now; return; }
  if(!dir) return;
  const Uint32 DELAY=360, RATE=85;
  if(now-g_navSince<DELAY || now-g_navLast<RATE) return;
  g_navLast=now;
  SDL_Event s; memset(&s,0,sizeof(s)); s.type=SDL_CONTROLLERBUTTONDOWN; s.cbutton.button=(Uint8)dir;
  SDL_PushEvent(&s);
}

struct Game {
  std::string path;
  std::string sourceRoot;
  std::string storageId;
  std::string file;
  std::string title;
  std::string key;
  std::string legacyKey;
  std::string pathKey;
  std::string fingerprint;
  SDL_Texture *cover = nullptr;
  Uint32 coverAt = 0;
  Uint64 coverUse = 0;
  Uint64 coverRequest = 0;
  bool coverQueued = false;
  bool triedCover = false;
  SDL_Texture *background = nullptr;
  Uint64 backgroundUse = 0;
  Uint64 backgroundRequest = 0;
  bool backgroundQueued = false;
  bool triedBackground = false;
  bool hasCfg = false;
  bool legacyUnique = false;
  int region = 0;
  long long played = 0;
  uint64_t fileSize = 0;
  long long modified = 0;
};

static void releaseGameArtwork(Game &game){
  if(game.cover) SDL_DestroyTexture(game.cover);
  if(game.background) SDL_DestroyTexture(game.background);
  game.cover=game.background=nullptr;
}

struct LibraryIdentityRecord {
  std::string id;
  std::string fingerprint;
  std::string canonicalPath;
  std::string storageId;
  std::string cachedTitle;
  int cachedRegion = 0;
  uint64_t fileSize = 0;
  long long modified = 0;
};

struct LibraryScanState {
  std::atomic_bool cancel{false};
  std::atomic_bool complete{false};
  std::mutex mutex;
  std::deque<Game> ready;
  size_t unsortedPublished=0;
};

static std::vector<LibraryIdentityRecord> g_libraryIdentities;
static std::unordered_set<std::string> g_claimedLibraryIds;
static bool g_libraryIdentitiesDirty=false;
static std::shared_ptr<LibraryScanState> g_libraryScan;
static std::thread g_libraryScanThread;
static std::vector<size_t> g_visibleGames;
static std::unordered_set<std::string> g_favorites;
enum class LibraryView { Recent, All, Favorites };
static LibraryView g_libraryView=LibraryView::Recent;
static bool g_settingsFocused=false;
static std::array<float,3> g_libraryTabOpen{1,0,0};
static Uint32 g_libraryAnimationTick=0;
static std::array<std::string,3> g_librarySelections;

static std::vector<Game> g_games;
static Uint64 g_coverUseSerial = 0;
static constexpr size_t COVER_CACHE_LIMIT = 64;
static constexpr size_t BACKGROUND_CACHE_LIMIT = 4;
static std::string g_backgroundTarget,g_backgroundCurrent,g_backgroundPrevious;
static Uint32 g_backgroundSince=0;

static std::string foldedKey(std::string key);
static Store g_recent;
static const char *RECENT_INI = "sdmc:/switch/armsx2-nx/recent.ini";
static const char *LIBRARY_INI = "sdmc:/switch/armsx2-nx/library.ini";

static void loadLibraryOrganization(){
  g_favorites.clear();
  const int count=std::clamp(atoi(storeGet(g_global,"Library/FavoriteCount","0")),0,65536);
  for(int index=0;index<count;index++){
    const char *id=storeGet(g_global,("Library/Favorite"+std::to_string(index)).c_str(),"");
    if(*id) g_favorites.insert(id);
  }
  const char *start=storeGet(g_global,"Wrapper/StartPage","recent");
  g_libraryView=!strcmp(start,"all")?LibraryView::All:!strcmp(start,"favorites")?LibraryView::Favorites:LibraryView::Recent;
  g_libraryTabOpen={0,0,0};
  g_libraryTabOpen[(int)g_libraryView]=1;
}

static void saveLibraryOrganization(){
  storeRemovePrefix(g_global,"Library/Favorite");
  storeSet(g_global,"Library/FavoriteCount",std::to_string(g_favorites.size()).c_str());
  size_t index=0;
  for(const auto &id:g_favorites)
    storeSet(g_global,("Library/Favorite"+std::to_string(index++)).c_str(),id.c_str());
  storeSave(g_global,LAUNCHER_INI);
}

static void rebuildVisibleGames(){
  g_visibleGames.clear();
  for(size_t index=0;index<g_games.size();index++){
    const Game &game=g_games[index];
    if(g_libraryView==LibraryView::Recent&&game.played<=0) continue;
    if(g_libraryView==LibraryView::Favorites&&!g_favorites.count(game.key)) continue;
    g_visibleGames.push_back(index);
  }
  if(g_libraryView==LibraryView::Recent)
    std::stable_sort(g_visibleGames.begin(),g_visibleGames.end(),[](size_t left,size_t right){
      return g_games[left].played>g_games[right].played;
    });
}

static Game *visibleGame(int index)
{
  return index>=0&&index<(int)g_visibleGames.size()?&g_games[g_visibleGames[index]]:nullptr;
}

// Where the cursor starts: on the game played last.
static int lastPlayedIndex()
{
  int best=0;
  for(int index=1;index<(int)g_visibleGames.size();index++)
    if(g_games[g_visibleGames[index]].played>g_games[g_visibleGames[best]].played) best=index;
  return best;
}

// Maps a stable game key back to its row in the current visible order, so a
// streaming scan can publish new rows without dragging the cursor around.
static int visibleIndexForKey(const std::string &key)
{
  if(key.empty()) return 0;
  for(int index=0;index<(int)g_visibleGames.size();index++)
    if(g_games[g_visibleGames[index]].key==key) return index;
  return 0;
}

static int libraryTabCount(){ return 3; }

static int libraryTabIndex(){ return (int)g_libraryView; }

static void selectLibraryTab(int tab,int &selection){
  if(Game *game=visibleGame(selection)) g_librarySelections[libraryTabIndex()]=game->key;
  tab=std::clamp(tab,0,libraryTabCount()-1);
  g_libraryView=(LibraryView)tab;
  rebuildVisibleGames();
  selection=visibleIndexForKey(g_librarySelections[tab]);
  beginScreenFx();
}

static int detectRegion(const std::string &file) {
  std::string tags; int depth = 0;
  for (char c : file) {
    if (c=='('||c=='[') depth++;
    else if (c==')'||c==']') { if (depth) depth--; if (depth==0) tags += '|'; }
    else if (depth) tags += (char)tolower((unsigned char)c);
  }
  auto has = [&](const char *s){ return tags.find(s) != std::string::npos; };
  if (has("japan")||has("ntsc-j")||has("jpn")||has("(j)")) return 3;
  if (has("usa")||has("ntsc-u")||has("america")||has("(u)")) return 1;
  if (has("europe")||has("pal")||has("australia")||has("(uk")||has("france")||
      has("germany")||has("spain")||has("ital")||has("(e)")) return 2;
  std::string l; for (char c : file) l += (char)tolower((unsigned char)c);
  if (l.find("ntsc-j")!=std::string::npos) return 3;
  if (l.find("ntsc-u")!=std::string::npos) return 1;
  return 0;
}
static void sortLibraryGames() {
  auto cmpTitle = [](const Game &a, const Game &b){ return strcasecmp(a.title.c_str(), b.title.c_str()) < 0; };
  std::sort(g_games.begin(), g_games.end(), [&](const Game &a, const Game &b){
    return cmpTitle(a, b);
  });
  rebuildVisibleGames();
}
static void recordPlayed(const Game &game){
  long long seq = atoll(storeGet(g_global,"Wrapper/PlaySeq","0")) + 1;
  char b[24]; snprintf(b,sizeof(b),"%lld",seq);
  storeSet(g_global,"Wrapper/PlaySeq",b);
  storeSet(g_recent,game.key.c_str(),b);
  if (game.legacyUnique && !game.legacyKey.empty())
    storeRemove(g_recent, game.legacyKey.c_str());
}

static bool hasDiscExt(const char *n) {
  const char *e = strrchr(n, '.');
  if (!e) return false;
  static const char *x[] = { ".iso",".chd",".cso",".zso",".bin",".mdf",".img",".gz" };
  for (auto s : x) if (!strcasecmp(e, s)) return true;
  return false;
}
static std::string toEmu(const std::string &path) {
  return path.rfind("sdmc:", 0) == 0 ? path.substr(5) : path;
}
static std::string join(const std::string &b, const std::string &n) { std::string r=b; if(!r.empty()&&r.back()=='/') r.pop_back(); return r+"/"+n; }
static std::string foldedKey(std::string key);

static std::string normalizeLocationPath(const std::string &input) {
  std::string path=trim(input);
  if(path.empty()) return {};
  std::string output;
  output.reserve(path.size()+1);
  bool slash=false;
  for(char c:path){
    if(c=='\\') c='/';
    if(c=='/'){
      if(slash) continue;
      slash=true;
    } else slash=false;
    output+=c;
  }
  size_t colon=output.find(':');
  if(colon!=std::string::npos && colon+1==output.size()) output+='/';
  size_t minimum=colon==std::string::npos?1:colon+2;
  while(output.size()>minimum && output.back()=='/') output.pop_back();
  return output;
}

static std::string pathIdentity(const std::string &input) {
  return foldedKey(normalizeLocationPath(input));
}

static std::vector<std::string> loadGameSources() {
  std::vector<std::string> paths;
  const int count=std::max(0,std::min(16,atoi(storeGet(g_global,"Wrapper/GamePathCount","0"))));
  for(int i=0;i<count;i++){
    std::string path=normalizeLocationPath(storeGet(g_global,("Wrapper/GamePath"+std::to_string(i)).c_str(),""));
    if(!path.empty()) paths.push_back(std::move(path));
  }
  std::unordered_set<std::string> seen;
  paths.erase(std::remove_if(paths.begin(),paths.end(),[&](const std::string &path){
    return !seen.insert(pathIdentity(path)).second;
  }),paths.end());
  return paths;
}

static void saveGameSources(const std::vector<std::string> &input) {
  std::vector<std::string> paths;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    std::string path=normalizeLocationPath(entry);
    if(!path.empty() && seen.insert(pathIdentity(path)).second && paths.size()<16) paths.push_back(std::move(path));
  }
  storeRemovePrefix(g_global,"Wrapper/GamePath");
  storeSet(g_global,"Wrapper/GamePathCount",std::to_string(paths.size()).c_str());
  for(size_t i=0;i<paths.size();i++)
    storeSet(g_global,("Wrapper/GamePath"+std::to_string(i)).c_str(),paths[i].c_str());
}

static std::vector<std::string> loadFavoriteFolders() {
  std::vector<std::string> paths;
  int count=std::max(0,std::min(24,atoi(storeGet(g_global,"Browser/FavoriteCount","0"))));
  std::unordered_set<std::string> seen;
  for(int i=0;i<count;i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    std::string path=normalizeLocationPath(storeGet(g_global,key.c_str(),""));
    if(!path.empty() && seen.insert(pathIdentity(path)).second) paths.push_back(std::move(path));
  }
  return paths;
}

static void saveFavoriteFolders(const std::vector<std::string> &input) {
  std::vector<std::string> paths;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    std::string path=normalizeLocationPath(entry);
    if(!path.empty()&&seen.insert(pathIdentity(path)).second&&paths.size()<24) paths.push_back(std::move(path));
  }
  storeRemovePrefix(g_global,"Browser/Favorite");
  storeSet(g_global,"Browser/FavoriteCount",std::to_string(paths.size()).c_str());
  for(size_t i=0;i<paths.size();i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    storeSet(g_global,key.c_str(),paths[i].c_str());
  }
  storeSave(g_global,LAUNCHER_INI);
}

// The SMB network shares, Storage/Smb* in launcher.ini: the cores read them there to connect their game's share
// (SwitchStorage::LoadSmbShares).
static std::vector<SwitchStorage::SmbShare> loadSmbSharesFromStore() {
  std::vector<SwitchStorage::SmbShare> shares;
  std::unordered_set<std::string> ids;
  int count=std::max(0,std::min(8,atoi(storeGet(g_global,"Storage/SmbCount","0"))));
  for(int i=0;i<count;i++){
    std::string prefix="Storage/Smb"+std::to_string(i);
    SwitchStorage::SmbShare share;
    share.id=storeGet(g_global,(prefix+"Id").c_str(),"");
    share.name=storeGet(g_global,(prefix+"Name").c_str(),"");
    share.server=storeGet(g_global,(prefix+"Server").c_str(),"");
    share.share=storeGet(g_global,(prefix+"Share").c_str(),"");
    share.path=storeGet(g_global,(prefix+"Path").c_str(),"");
    share.user=storeGet(g_global,(prefix+"User").c_str(),"");
    share.password=storeGet(g_global,(prefix+"Password").c_str(),"");
    share.domain=storeGet(g_global,(prefix+"Domain").c_str(),"");
    const char *automatic=storeGet(g_global,(prefix+"AutoMount").c_str(),"true");
    share.autoMount=!strcmp(automatic,"true")||!strcmp(automatic,"1");
    if(!SwitchStorage::SmbRootPath(share.id).empty()&&!share.server.empty()&&!share.share.empty()&&ids.insert(share.id).second)
      shares.push_back(std::move(share));
  }
  return shares;
}

static void saveSmbShares(const std::vector<SwitchStorage::SmbShare> &shares) {
  storeRemovePrefix(g_global,"Storage/Smb");
  storeSet(g_global,"Storage/SmbCount",std::to_string(shares.size()).c_str());
  for(size_t i=0;i<shares.size();i++){
    const auto &share=shares[i]; std::string prefix="Storage/Smb"+std::to_string(i);
    storeSet(g_global,(prefix+"Id").c_str(),share.id.c_str());
    storeSet(g_global,(prefix+"Name").c_str(),share.name.c_str());
    storeSet(g_global,(prefix+"Server").c_str(),share.server.c_str());
    storeSet(g_global,(prefix+"Share").c_str(),share.share.c_str());
    storeSet(g_global,(prefix+"Path").c_str(),share.path.c_str());
    storeSet(g_global,(prefix+"User").c_str(),share.user.c_str());
    storeSet(g_global,(prefix+"Password").c_str(),share.password.c_str());
    storeSet(g_global,(prefix+"Domain").c_str(),share.domain.c_str());
    storeSet(g_global,(prefix+"AutoMount").c_str(),share.autoMount?"true":"false");
  }
  storeSave(g_global,LAUNCHER_INI);
}

// Wakes the UI loop, which waits for events, from a worker thread.
static void wakeUi(int code) {
  SDL_Event wake{};
  wake.type=SDL_USEREVENT;
  wake.user.code=code;
  SDL_PushEvent(&wake);
}

static void updaterWake(void *) { wakeUi(0x55504454); } // UPDT

static bool isJunkToken(const std::string &tok) {
  std::string l;
  for (char c : tok) l += (char)tolower((unsigned char)c);
  static const char *junk[] = {
    "pal","ntsc","ntsc-u","ntsc-j","ntscu","ntscj","usa","us","europe","eu","japan","jp","jpn",
    "world","korea","asia","multi","multi3","multi5","nkit","redump","proper","unl","disc","cd","dvd",
    "iso","chd","cso","zso","enfrespt",
  };
  for (auto j : junk) if (l == j) return true;
  if (l.size() >= 2 && l[0] == 'v' && isdigit((unsigned char)l[1])) return true;
  return false;
}
static std::string cleanTitle(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o; int depth = 0;
  for (char c : s) {
    if (c == '(' || c == '[' || c == '{') depth++;
    else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; }
    else if (!depth) o += (c == '_') ? ' ' : c;
  }
  std::string w; bool sp = true;
  for (char c : o) { if (isspace((unsigned char)c)) { if (!sp) w += ' '; sp = true; } else { w += c; sp = false; } }
  o = trim(w);
  std::string filtered;
  for(size_t start=0;start<o.size();){
    size_t end=o.find(' ',start);
    std::string token=o.substr(start,end==std::string::npos?std::string::npos:end-start);
    if(foldedKey(token)!="enfrespt"){
      if(!filtered.empty()) filtered+=' ';
      filtered+=token;
    }
    if(end==std::string::npos) break;
    start=end+1;
  }
  o=std::move(filtered);
  for (;;) {
    size_t p = o.find_last_of(" -");
    std::string last = (p == std::string::npos) ? o : o.substr(p + 1);
    if (!last.empty() && isJunkToken(last) && p != std::string::npos) {
      o = trim(o.substr(0, p));
      while (!o.empty() && (o.back() == '-' || o.back() == ' ' || o.back() == '.')) o.pop_back();
    } else break;
  }
  return trim(o);
}
static std::string sanitize(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o;
  for (char c : s) o += (isalnum((unsigned char)c) || c=='-'||c=='_') ? c : '_';
  return o;
}

static std::string foldedKey(std::string key) {
  std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return key;
}

static std::string makeLegacyPathKey(const std::string &file, const std::string &path) {
  std::string base = sanitize(file);
  if (base.empty()) base = "game";
  if (base.size() > 80) base.resize(80);

  uint64_t hash = 1469598103934665603ULL;
  for (unsigned char c : pathIdentity(path)) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  char suffix[24];
  snprintf(suffix, sizeof(suffix), "-%016llx", (unsigned long long)hash);
  return base + suffix;
}

static const char *gameStoreGet(Store &store, const Game &game, const char *def) {
  const char *value = storeGet(store, game.key.c_str(), "");
  if (*value) return value;
  if(!game.pathKey.empty()){
    value=storeGet(store,game.pathKey.c_str(),"");
    if(*value) return value;
  }
  if (!game.legacyUnique || game.legacyKey.empty()) return def;
  return storeGet(store, game.legacyKey.c_str(), def);
}

static bool gameFileExists(const char *dir, const Game &game, const char *extension) {
  if (regularFileExists(std::string(dir) + "/" + game.key + extension))
    return true;
  if (!game.pathKey.empty() && regularFileExists(std::string(dir)+"/"+game.pathKey+extension))
    return true;
  return game.legacyUnique && !game.legacyKey.empty() &&
         regularFileExists(std::string(dir) + "/" + game.legacyKey + extension);
}

static void stopGameScan();
static void pumpGameScan();
static bool pathAtOrBelow(const std::string &path,const std::string &root);

// The shares that connect at startup (or the one a HOME Menu shortcut's game is on), one after another on a thread of
// their own. A library scan waits for those its folders are on (scanGames).
struct SmbAutoMountState {
  std::atomic_bool cancel{false};
  std::atomic_bool complete{false};
  std::vector<std::string> ids;
  std::mutex mutex;
  std::vector<std::string> mountedRoots;
};
static std::shared_ptr<SmbAutoMountState> g_smbAutoMount;
static std::thread g_smbAutoMountThread;
// The connections the last library scan waited for: shares another one connects get their folders scanned again.
static std::weak_ptr<SmbAutoMountState> g_scannedAutoMount;

static void stopAutoMountShares() {
  if(g_smbAutoMount) g_smbAutoMount->cancel.store(true,std::memory_order_release);
  if(g_smbAutoMountThread.joinable()) g_smbAutoMountThread.join();
  g_smbAutoMount.reset();
}

static void startAutoMountShares(const std::string &requiredPath={}) {
  stopAutoMountShares();
  std::vector<SwitchStorage::SmbShare> shares;
  for(const auto &share:loadSmbSharesFromStore())
    if(share.autoMount||(!requiredPath.empty()&&pathAtOrBelow(requiredPath,SwitchStorage::SmbRootPath(share.id))))
      shares.push_back(share);
  if(shares.empty()) return;
  auto state=std::make_shared<SmbAutoMountState>();
  for(const auto &share:shares) state->ids.push_back(share.id);
  g_smbAutoMount=state;
  g_smbAutoMountThread=std::thread([state,shares=std::move(shares)]{
    for(const auto &share:shares){
      if(state->cancel.load(std::memory_order_acquire)) break;
      std::string error;
      if(SwitchStorage::MountSmb(share,&error,&state->cancel)){
        std::lock_guard<std::mutex> lock(state->mutex);
        state->mountedRoots.push_back(SwitchStorage::SmbRootPath(share.id));
      }
      wakeUi(0x534d424d); // SMBM
    }
    state->complete.store(true,std::memory_order_release);
    wakeUi(0x534d424d);
  });
}

// The roots of the shares connected since the last call.
static std::vector<std::string> pumpAutoMountShares() {
  auto state=g_smbAutoMount;
  if(!state) return {};
  std::vector<std::string> roots;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    roots.swap(state->mountedRoots);
  }
  if(state->complete.load(std::memory_order_acquire)){
    if(g_smbAutoMountThread.joinable()) g_smbAutoMountThread.join();
    g_smbAutoMount.reset();
  }
  return roots;
}

// Wakes the library when a share drops or connects again (SwitchStorage's keeper thread).
static void storageStatusWake(void *) { wakeUi(0x534d4253); } // SMBS

static void fingerprintMix(uint64_t &first,uint64_t &second,const void *data,size_t size)
{
  const auto *bytes=static_cast<const unsigned char*>(data);
  for(size_t index=0;index<size;index++){
    first^=bytes[index]; first*=1099511628211ULL;
    second^=(uint64_t)bytes[index]+0x9e3779b97f4a7c15ULL+(second<<6)+(second>>2);
    second*=0x100000001b3ULL;
  }
}

static std::string fingerprintGameFile(const std::string &path,uint64_t size)
{
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return {};
  uint64_t first=1469598103934665603ULL,second=0xcbf29ce484222325ULL;
  fingerprintMix(first,second,&size,sizeof(size));
  constexpr size_t blockSize=64*1024;
  std::vector<unsigned char> block(blockSize);
  std::array<uint64_t,3> offsets{{0,size>blockSize?size/2:0,size>blockSize?size-blockSize:0}};
  for(uint64_t offset:offsets){
    if(fseeko(file,(off_t)offset,SEEK_SET)!=0) continue;
    const size_t count=fread(block.data(),1,block.size(),file);
    fingerprintMix(first,second,block.data(),count);
  }
  fclose(file);
  char result[40];
  snprintf(result,sizeof(result),"%016llx%016llx",
           (unsigned long long)first,(unsigned long long)second);
  return result;
}

static void loadLibraryIdentities()
{
  g_libraryIdentities.clear();
  const int count=std::max(0,std::min(4096,atoi(storeGet(g_library,"IdentityCount","0"))));
  std::unordered_set<std::string> ids;
  for(int index=0;index<count;index++){
    const std::string prefix="Identity"+std::to_string(index)+"/";
    LibraryIdentityRecord record;
    record.id=storeGet(g_library,(prefix+"Id").c_str(),"");
    record.fingerprint=storeGet(g_library,(prefix+"Fingerprint").c_str(),"");
    record.canonicalPath=normalizeLocationPath(storeGet(g_library,(prefix+"Path").c_str(),""));
    record.storageId=storeGet(g_library,(prefix+"Storage").c_str(),"");
    record.cachedTitle=storeGet(g_library,(prefix+"Title").c_str(),"");
    record.cachedRegion=atoi(storeGet(g_library,(prefix+"Region").c_str(),"0"));
    record.fileSize=strtoull(storeGet(g_library,(prefix+"Size").c_str(),"0"),nullptr,10);
    record.modified=atoll(storeGet(g_library,(prefix+"Modified").c_str(),"0"));
    if(!record.id.empty()&&!record.fingerprint.empty()&&ids.insert(record.id).second)
      g_libraryIdentities.push_back(std::move(record));
  }
}

static void saveLibraryIdentities()
{
  if(!g_libraryIdentitiesDirty) return;
  g_library.kv.clear();
  storeSet(g_library,"IdentityCount",std::to_string(g_libraryIdentities.size()).c_str());
  for(size_t index=0;index<g_libraryIdentities.size();index++){
    const auto &record=g_libraryIdentities[index];
    const std::string prefix="Identity"+std::to_string(index)+"/";
    storeSet(g_library,(prefix+"Id").c_str(),record.id.c_str());
    storeSet(g_library,(prefix+"Fingerprint").c_str(),record.fingerprint.c_str());
    storeSet(g_library,(prefix+"Path").c_str(),record.canonicalPath.c_str());
    storeSet(g_library,(prefix+"Storage").c_str(),record.storageId.c_str());
    storeSet(g_library,(prefix+"Title").c_str(),record.cachedTitle.c_str());
    storeSet(g_library,(prefix+"Region").c_str(),std::to_string(record.cachedRegion).c_str());
    storeSet(g_library,(prefix+"Size").c_str(),std::to_string(record.fileSize).c_str());
    storeSet(g_library,(prefix+"Modified").c_str(),std::to_string(record.modified).c_str());
  }
  if(storeSave(g_library,LIBRARY_INI)) g_libraryIdentitiesDirty=false;
}

static LibraryIdentityRecord &assignStableIdentity(Game &game)
{
  const std::string normalized=pathIdentity(game.path);
  LibraryIdentityRecord *matched=nullptr;
  for(auto &record:g_libraryIdentities){
    if(g_claimedLibraryIds.count(record.id)) continue;
    if(pathIdentity(record.canonicalPath)!=normalized)continue;
    if(record.fingerprint==game.fingerprint){matched=&record;break;}
    // A different disc replaced the file at this exact path. Retire the path
    // association so the old game's settings/covers cannot silently migrate.
    record.canonicalPath.clear();
    g_libraryIdentitiesDirty=true;
  }
  if(!matched){
    for(auto &record:g_libraryIdentities){
      if(g_claimedLibraryIds.count(record.id)||record.fingerprint!=game.fingerprint)continue;
      const bool sameStorage=!record.storageId.empty()?record.storageId==game.storageId:
        pathAtOrBelow(record.canonicalPath,game.sourceRoot);
      if(!sameStorage)continue;
      // Reserve identities whose original file still exists. This makes the
      // path phase deterministic when byte-identical duplicates are scanned in
      // a different directory order; fingerprint fallback is only for moves.
      struct stat existing{};
      if(!record.canonicalPath.empty()&&stat(record.canonicalPath.c_str(),&existing)==0&&
         S_ISREG(existing.st_mode))continue;
      matched=&record;break;
    }
  }
  if(!matched){
    LibraryIdentityRecord record;
    std::string stem="ps2-"+(game.fingerprint.empty()?std::string("unknown"):game.fingerprint.substr(0,20));
    record.id=stem;
    for(unsigned suffix=2;std::any_of(g_libraryIdentities.begin(),g_libraryIdentities.end(),
        [&](const auto &item){ return item.id==record.id; });suffix++) record.id=stem+"-"+std::to_string(suffix);
    g_libraryIdentities.push_back(std::move(record));
    matched=&g_libraryIdentities.back();
  }
  const std::string canonicalPath=normalizeLocationPath(game.path);
  const bool metadataChanged=matched->fileSize!=game.fileSize||matched->modified!=game.modified;
  const bool identityChanged=matched->fingerprint!=game.fingerprint||
      pathIdentity(matched->canonicalPath)!=pathIdentity(canonicalPath);
  game.key=matched->id;
  game.title=(!metadataChanged&&!matched->cachedTitle.empty())?matched->cachedTitle:cleanTitle(game.file);
  game.region=metadataChanged?detectRegion(game.file):matched->cachedRegion;
  const bool cacheChanged=identityChanged||metadataChanged||
      matched->cachedTitle!=game.title||matched->cachedRegion!=game.region;
  matched->fingerprint=game.fingerprint;
  matched->canonicalPath=canonicalPath;
  matched->storageId=game.storageId;
  matched->cachedTitle=game.title;
  matched->cachedRegion=game.region;
  matched->fileSize=game.fileSize;
  matched->modified=game.modified;
  g_claimedLibraryIds.insert(game.key);
  if(cacheChanged) g_libraryIdentitiesDirty=true;
  return *matched;
}

static void stopGameScan()
{
  if(g_libraryScan) g_libraryScan->cancel.store(true,std::memory_order_release);
  if(g_libraryScanThread.joinable()) g_libraryScanThread.join();
  g_libraryScan.reset();
}

static std::string storageIdForSource(const std::string &source)
{
  for(const auto &share:loadSmbSharesFromStore())
    if(pathAtOrBelow(source,SwitchStorage::SmbRootPath(share.id))) return "smb:"+share.id;
  return pathIdentity(source).rfind("sdmc:",0)==0?"sdmc":"path:"+pathIdentity(source);
}

static void scanGames(const std::vector<std::string> &sourcePaths)
{
  stopGameScan();
  cancelQueuedCoverDecodes();
  for(auto &game:g_games) releaseGameArtwork(game);
  g_games.clear(); g_visibleGames.clear(); g_coverUseSerial=0; g_claimedLibraryIds.clear();
  std::vector<std::pair<std::string,std::string>> sources;
  sources.reserve(sourcePaths.size());
  for(const auto &path:sourcePaths) sources.emplace_back(path,storageIdForSource(path));
  // Unchanged files retain their sampled content fingerprint. This avoids reading
  // up to 192 KiB from every disc image on each launcher start. A changed size or
  // mtime falls through to fingerprintGameFile(), refreshing identity and metadata.
  std::unordered_map<std::string,LibraryIdentityRecord> identityCache;
  identityCache.reserve(g_libraryIdentities.size());
  for(const auto &record:g_libraryIdentities){
    if(!record.canonicalPath.empty()&&!record.fingerprint.empty())
      identityCache[pathIdentity(record.canonicalPath)]=record;
  }
  auto state=std::make_shared<LibraryScanState>();
  g_libraryScan=state;
  const int firstPage=std::max(1,g_gridColumns*g_gridRows);
  auto autoMount=g_smbAutoMount;
  g_scannedAutoMount=autoMount;
  g_libraryScanThread=std::thread([state,sources=std::move(sources),
                                   identityCache=std::move(identityCache),firstPage,autoMount]{
    // A folder on a share still connecting at startup comes last, once the share is connected or could not be.
    const auto connecting=[&](const std::string &storageId){
      if(!autoMount||storageId.rfind("smb:",0)!=0) return false;
      const std::string id=storageId.substr(4);
      return !autoMount->complete.load(std::memory_order_acquire)&&
             std::find(autoMount->ids.begin(),autoMount->ids.end(),id)!=autoMount->ids.end()&&
             !SwitchStorage::IsSmbMounted(id);
    };
    std::vector<std::pair<std::string,std::string>> ordered,waiting;
    for(const auto &source:sources) (connecting(source.second)?waiting:ordered).push_back(source);
    ordered.insert(ordered.end(),waiting.begin(),waiting.end());
    std::unordered_set<std::string> seenPaths;
    size_t queued=0;
    for(const auto &[source,storageId]:ordered){
      if(state->cancel.load(std::memory_order_acquire)) break;
      while(connecting(storageId)&&!state->cancel.load(std::memory_order_acquire)) svcSleepThread(100'000'000ULL);
#ifndef __SWITCH2__
      // A USB drive mounts in the background after the launcher starts: its folders get a few seconds to appear.
      if(source.rfind("ums",0)==0){
        for(int attempt=0;attempt<50&&!state->cancel.load(std::memory_order_acquire);attempt++){
          struct stat sourceInfo{};
          if(stat(source.c_str(),&sourceInfo)==0) break;
          svcSleepThread(100'000'000ULL);
        }
      }
#endif
      DIR *directory=opendir(source.c_str());
      if(!directory) continue;
      while(!state->cancel.load(std::memory_order_acquire)){
        dirent *entry=readdir(directory);
        if(!entry) break;
        if(entry->d_name[0]=='.'||!hasDiscExt(entry->d_name)) continue;
        std::string full=join(source,entry->d_name);
        if(!seenPaths.insert(pathIdentity(full)).second) continue;
        struct stat info{};
        if(stat(full.c_str(),&info)!=0||!S_ISREG(info.st_mode)) continue;
        Game game;
        game.file=entry->d_name; game.path=std::move(full);
        game.sourceRoot=source; game.storageId=storageId;
        game.legacyKey=sanitize(game.file);
        game.pathKey=makeLegacyPathKey(game.file,game.path);
        game.fileSize=static_cast<uint64_t>(info.st_size);
        game.modified=static_cast<long long>(info.st_mtime);
        const auto cached=identityCache.find(pathIdentity(game.path));
        if(cached!=identityCache.end()&&cached->second.fileSize==game.fileSize&&
           cached->second.modified==game.modified)
          game.fingerprint=cached->second.fingerprint;
        else
          game.fingerprint=fingerprintGameFile(game.path,game.fileSize);
        if(game.fingerprint.empty()) continue;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->ready.push_back(std::move(game));
          queued++;
        }
        if(queued==(size_t)firstPage||queued%8==0){
          SDL_Event wake{}; wake.type=SDL_USEREVENT; wake.user.code=0x5343414e; // SCAN
          SDL_PushEvent(&wake);
        }
      }
      closedir(directory);
    }
    state->complete.store(true,std::memory_order_release);
    SDL_Event wake{}; wake.type=SDL_USEREVENT; wake.user.code=0x5343414e;
    SDL_PushEvent(&wake);
  });
}

static void pumpGameScan()
{
  auto state=g_libraryScan;
  if(!state) return;
  // Identity migration and per-game file checks stay on the SDL thread: publish for at most 4 ms per frame, so input
  // and rendering stay smooth. (A scan starts from an empty list, and the scan thread skips repeated paths.)
  const Uint32 start=SDL_GetTicks();
  size_t published=0;
  for(;;){
    Game game;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if(state->ready.empty()) break;
      game=std::move(state->ready.front());
      state->ready.pop_front();
    }
    assignStableIdentity(game);
    const char *customTitle=gameStoreGet(g_titles,game,"");
    if(*customTitle) game.title=customTitle;
    game.played=atoll(gameStoreGet(g_recent,game,"0"));
    game.hasCfg=gameFileExists(GAMECFG_DIR,game,".ini");
    g_games.push_back(std::move(game));
    published++;
    if(SDL_GetTicks()-start>=4) break;
  }
  if(published){
    state->unsortedPublished+=published;
    if(g_games.size()<=24||state->unsortedPublished>=16){
      std::map<std::string,size_t> counts;
      for(const auto &game:g_games)counts[foldedKey(game.legacyKey)]++;
      for(auto &game:g_games)game.legacyUnique=counts[foldedKey(game.legacyKey)]==1;
      sortLibraryGames();state->unsortedPublished=0;
    }else rebuildVisibleGames();
  }
  bool drained=false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    drained=state->ready.empty();
  }
  if(state->complete.load(std::memory_order_acquire)&&drained){
    if(g_libraryScanThread.joinable()) g_libraryScanThread.join();
    std::map<std::string,size_t> counts;
    for(const auto &game:g_games)counts[foldedKey(game.legacyKey)]++;
    for(auto &game:g_games)game.legacyUnique=counts[foldedKey(game.legacyKey)]==1;
    sortLibraryGames();
    g_libraryScan.reset();
    saveLibraryIdentities();
  }
}
static std::string coverPath(const Game &g) {
  return std::string(COVERS_DIR) + "/" + g.key + ".png";
}
static std::string backgroundPath(const Game &game){
  return std::string(COVERS_DIR)+"/"+game.key+".background.png";
}

static std::string artworkKey(const Game &game,const char *field){
  return "Artwork/"+game.key+"/"+field;
}

static std::vector<std::string> coverCandidatePaths(const Game &g) {
  std::vector<std::string> paths{coverPath(g)};
  if(!g.pathKey.empty()){
    const std::string legacy=std::string(COVERS_DIR)+"/"+g.pathKey+".png";
    if(std::find(paths.begin(),paths.end(),legacy)==paths.end())paths.emplace_back(legacy);
  }
  if(g.legacyUnique&&!g.legacyKey.empty()){
    const std::string legacy=std::string(COVERS_DIR)+"/"+g.legacyKey+".png";
    if(std::find(paths.begin(),paths.end(),legacy)==paths.end())paths.emplace_back(legacy);
  }
  return paths;
}
static std::string existingCoverPath(const Game &g) {
  const std::vector<std::string> paths=coverCandidatePaths(g);
  for(const std::string &path:paths)if(regularFileExists(path))return path;
  return paths.front();
}

static Game *findGameByKey(const std::string &key) {
  if(key.empty()) return nullptr;
  for (auto &game : g_games)
    if (game.key == key) return &game;
  for(auto &game:g_games) if(game.pathKey==key) return &game;
  Game *match = nullptr;
  for (auto &game : g_games) {
    if (!game.legacyUnique || game.legacyKey != key) continue;
    if (match) return nullptr;
    match = &game;
  }
  return match;
}

static constexpr int COVER_REQUEST_BUDGET = 48;
static constexpr int COVER_UPLOAD_BUDGET = 2;
static constexpr size_t COVER_JOB_LIMIT = 96;
static constexpr size_t COVER_READY_LIMIT = 4;
static int g_cover_budget = 1 << 30;

struct CoverDecodeJob {
  std::string key;
  bool background=false;
  std::vector<std::string> paths;
  Uint64 request=0;
  Uint64 epoch=0;
};
struct CoverDecodeResult {
  std::string key;
  bool background=false;
  Uint64 request=0;
  int width=0,height=0;
  std::vector<Uint8> pixels;
};
static std::mutex g_coverDecodeMutex;
static std::condition_variable g_coverDecodeCondition;
static std::deque<CoverDecodeJob> g_coverDecodeJobs;
static std::deque<CoverDecodeResult> g_coverDecodeReady;
static std::thread g_coverDecodeWorker;
static bool g_coverDecodeStarted=false,g_coverDecodeStop=false;
static Uint64 g_coverDecodeEpoch=1,g_coverRequestSerial=0;

static CoverDecodeResult decodeCover(const CoverDecodeJob &job) {
  CoverDecodeResult result;result.key=job.key;result.background=job.background;result.request=job.request;
  SDL_Surface *source=nullptr;
  for(const std::string &path:job.paths){source=IMG_Load(path.c_str());if(source)break;}
  if(!source||source->w<1||source->h<1||source->w>8192||source->h>8192||
     (Uint64)source->w*(Uint64)source->h>16ull*1024*1024){
    if(source)SDL_FreeSurface(source);
    return result;
  }
  const int maxWidth=job.background?1280:360,maxHeight=job.background?720:540;
  int width=source->w,height=source->h;
  if(width>maxWidth){height=(int)((long long)height*maxWidth/width);width=maxWidth;}
  if(height>maxHeight){width=(int)((long long)width*maxHeight/height);height=maxHeight;}
  width=std::max(1,width);height=std::max(1,height);
  SDL_Surface *rgba=SDL_CreateRGBSurfaceWithFormat(0,width,height,32,SDL_PIXELFORMAT_RGBA32);
  if(!rgba){SDL_FreeSurface(source);return result;}
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  const bool converted=SDL_BlitScaled(source,nullptr,rgba,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);SDL_FreeSurface(source);
  if(!converted){SDL_FreeSurface(rgba);return result;}
  const bool mustLock=SDL_MUSTLOCK(rgba);
  if(mustLock&&SDL_LockSurface(rgba)!=0){SDL_FreeSurface(rgba);return result;}
  result.pixels.resize((size_t)width*(size_t)height*4);
  for(int row=0;row<height;row++)memcpy(
      result.pixels.data()+(size_t)row*(size_t)width*4,
      (const Uint8*)rgba->pixels+(size_t)row*(size_t)rgba->pitch,(size_t)width*4);
  if(mustLock)SDL_UnlockSurface(rgba);
  SDL_FreeSurface(rgba);result.width=width;result.height=height;
  return result;
}

static void coverDecodeThread() {
  for(;;){
    CoverDecodeJob job;
    {
      std::unique_lock<std::mutex> lock(g_coverDecodeMutex);
      g_coverDecodeCondition.wait(lock,[]{return g_coverDecodeStop||
          (!g_coverDecodeJobs.empty()&&g_coverDecodeReady.size()<COVER_READY_LIMIT);});
      if(g_coverDecodeStop)return;
      job=std::move(g_coverDecodeJobs.front());g_coverDecodeJobs.pop_front();
    }
    CoverDecodeResult result=decodeCover(job);bool publish=false;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(!g_coverDecodeStop&&job.epoch==g_coverDecodeEpoch){
        g_coverDecodeReady.emplace_back(std::move(result));publish=true;
      }
    }
    if(publish){SDL_Event wake{};wake.type=SDL_USEREVENT;wake.user.code=0x434f5652;SDL_PushEvent(&wake);}
  }
}

static void startCoverDecodeWorker() {
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
  if(g_coverDecodeStarted)return;
  g_coverDecodeStop=false;g_coverDecodeStarted=true;
  g_coverDecodeWorker=std::thread(coverDecodeThread);
}

static void stopCoverDecodeWorker() {
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    if(!g_coverDecodeStarted)return;
    g_coverDecodeStop=true;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  g_coverDecodeCondition.notify_all();
  if(g_coverDecodeWorker.joinable())g_coverDecodeWorker.join();
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);g_coverDecodeStarted=false;
}

static void cancelQueuedCoverDecodes() {
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    ++g_coverDecodeEpoch;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  for(Game &game:g_games){game.coverQueued=game.backgroundQueued=false;game.coverRequest=game.backgroundRequest=0;}
  g_coverDecodeCondition.notify_all();
}

static void queueCoverDecode(Game &game,bool priority,bool background=false) {
  bool &queued=background?game.backgroundQueued:game.coverQueued;
  bool &tried=background?game.triedBackground:game.triedCover;
  Uint64 &request=background?game.backgroundRequest:game.coverRequest;
  if((background?game.background:game.cover)||tried) return;
  if(queued){
    if(priority){
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      const auto found=std::find_if(g_coverDecodeJobs.begin(),g_coverDecodeJobs.end(),
          [&](const CoverDecodeJob &job){return job.request==request;});
      if(found!=g_coverDecodeJobs.end()&&found!=g_coverDecodeJobs.begin()){
        CoverDecodeJob job=std::move(*found);g_coverDecodeJobs.erase(found);
        g_coverDecodeJobs.emplace_front(std::move(job));g_coverDecodeCondition.notify_one();
      }
    }
    return;
  }
  if(g_cover_budget<=0)return;
  --g_cover_budget;
  CoverDecodeJob job;job.key=game.key;job.background=background;
  job.paths=background?std::vector<std::string>{backgroundPath(game)}:coverCandidatePaths(game);
  job.request=++g_coverRequestSerial;request=job.request;queued=true;
  CoverDecodeJob dropped;bool didDrop=false;
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);job.epoch=g_coverDecodeEpoch;
    if(g_coverDecodeJobs.size()>=COVER_JOB_LIMIT){
      dropped=std::move(g_coverDecodeJobs.back());g_coverDecodeJobs.pop_back();didDrop=true;
    }
    if(priority)g_coverDecodeJobs.emplace_front(std::move(job));
    else g_coverDecodeJobs.emplace_back(std::move(job));
  }
  if(didDrop) if(Game *old=findGameByKey(dropped.key)){
    Uint64 &oldRequest=dropped.background?old->backgroundRequest:old->coverRequest;
    if(oldRequest==dropped.request){
      (dropped.background?old->backgroundQueued:old->coverQueued)=false;
      oldRequest=0;
    }
  }
  g_coverDecodeCondition.notify_one();
}

static void touchCover(Game &g) {
  if (g.cover) g.coverUse = ++g_coverUseSerial;
}

static void evictLeastRecentlyUsedCover() {
  Game *victim = nullptr;
  for (auto &candidate : g_games)
    if (candidate.cover && (!victim || candidate.coverUse < victim->coverUse)) victim = &candidate;
  if (!victim) return;
  SDL_DestroyTexture(victim->cover);
  victim->cover = nullptr;
  victim->coverUse = 0;
  victim->triedCover = false;
}

static void installCover(Game &g, SDL_Texture *cover) {
  if (!cover) return;
  size_t resident = 0;
  for (const auto &candidate : g_games) if (candidate.cover) resident++;
  if (resident >= COVER_CACHE_LIMIT) evictLeastRecentlyUsedCover();
  g.cover = cover;
  g.coverAt = SDL_GetTicks();
  touchCover(g);
}

static void installBackground(Game &game,SDL_Texture *texture){
  size_t resident=0;
  Game *victim=nullptr;
  for(Game &candidate:g_games){
    if(!candidate.background) continue;
    ++resident;
    if(candidate.key==g_backgroundCurrent||candidate.key==g_backgroundPrevious) continue;
    if(!victim||candidate.backgroundUse<victim->backgroundUse) victim=&candidate;
  }
  if(resident>=BACKGROUND_CACHE_LIMIT){
    if(!victim){ SDL_DestroyTexture(texture); return; }
    SDL_DestroyTexture(victim->background);victim->background=nullptr;
    victim->backgroundUse=0;victim->triedBackground=false;
  }
  game.background=texture;game.backgroundUse=++g_coverUseSerial;
}

static SDL_Texture *uploadCoverTexture(const CoverDecodeResult &result) {
  if(result.width<1||result.height<1||result.pixels.empty()||!g_ren)return nullptr;
  SDL_Texture *texture=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_STATIC,result.width,result.height);
  if(texture&&SDL_UpdateTexture(texture,nullptr,result.pixels.data(),result.width*4)!=0){
    SDL_DestroyTexture(texture);texture=nullptr;
  }
  if(!texture){
    SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<Uint8*>(result.pixels.data()),result.width,result.height,
        32,result.width*4,SDL_PIXELFORMAT_RGBA32);
    if(surface){texture=SDL_CreateTextureFromSurface(g_ren,surface);SDL_FreeSurface(surface);}
  }
  if(texture)SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  return texture;
}

static void pumpCoverDecodeResults() {
  int uploads=0,processed=0;
  while(processed<12){
    CoverDecodeResult result;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(g_coverDecodeReady.empty())break;
      if(!g_coverDecodeReady.front().pixels.empty()&&uploads>=COVER_UPLOAD_BUDGET)break;
      result=std::move(g_coverDecodeReady.front());g_coverDecodeReady.pop_front();
    }
    g_coverDecodeCondition.notify_one();++processed;
    Game *game=findGameByKey(result.key);
    if(!game||(result.background?game->backgroundRequest:game->coverRequest)!=result.request)continue;
    (result.background?game->backgroundQueued:game->coverQueued)=false;
    (result.background?game->triedBackground:game->triedCover)=true;
    if(!result.pixels.empty()){
      SDL_Texture *texture=uploadCoverTexture(result);++uploads;
      if(texture){
        if(result.background) installBackground(*game,texture);
        else installCover(*game,texture);
      }
    }
  }
}

static void ensureCover(Game &g,bool priority=false) {
  if (g.cover) { touchCover(g); return; }
  queueCoverDecode(g,priority);
}
static void reloadCover(Game &g) {
  if (g.cover) { SDL_DestroyTexture(g.cover); g.cover = nullptr; }
  g.coverUse=0;g.triedCover=false;g.coverQueued=false;g.coverRequest=0;
  g_cover_budget=std::max(g_cover_budget,1);queueCoverDecode(g,true);
}

static void reloadBackground(Game &game){
  if(game.background) SDL_DestroyTexture(game.background);
  game.background=nullptr;game.backgroundUse=0;game.triedBackground=false;
  game.backgroundQueued=false;game.backgroundRequest=0;
}

static SDL_Rect fitArtworkRect(int width,int height,const SDL_Rect &bounds){
  if(width<1||height<1||bounds.w<1||bounds.h<1) return {bounds.x,bounds.y,0,0};
  int w=bounds.w,h=std::max(1,(int)((long long)height*w/width));
  if(h>bounds.h){ h=bounds.h;w=std::max(1,(int)((long long)width*h/height)); }
  return {bounds.x+(bounds.w-w)/2,bounds.y+(bounds.h-h)/2,w,h};
}

static void drawBackgroundArtwork(const std::string &key,Uint8 alpha){
  Game *game=findGameByKey(key);
  if(!game||!alpha) return;
  SDL_Texture *texture=game->background?game->background:game->triedBackground?game->cover:nullptr;
  if(!texture) return;
  if(game->background) game->backgroundUse=++g_coverUseSerial;
  else touchCover(*game);
  int width=0,height=0;SDL_QueryTexture(texture,nullptr,nullptr,&width,&height);
  if(width<1||height<1) return;
  SDL_Rect src{0,0,width,height},destination{0,0,SW,SH};
  if((long long)width*SH>(long long)height*SW){src.w=height*SW/SH;src.x=(width-src.w)/2;}
  else {src.h=width*SH/SW;src.y=(height-src.h)/2;}
  SDL_SetTextureColorMod(texture,205,205,205);SDL_SetTextureAlphaMod(texture,alpha);
  SDL_RenderCopy(g_ren,texture,&src,&destination);
  SDL_SetTextureColorMod(texture,255,255,255);SDL_SetTextureAlphaMod(texture,255);
}

static void drawClassicBackground(){
  Game *target=findGameByKey(g_backgroundTarget);
  bool ready=!target;
  if(target){
    if(target->background) target->backgroundUse=++g_coverUseSerial;
    else queueCoverDecode(*target,true,true);
    if(target->triedBackground&&!target->background) ensureCover(*target,true);
    ready=target->background||(target->triedBackground&&(target->cover||target->triedCover));
  }
  if(ready&&g_backgroundCurrent!=g_backgroundTarget){
    g_backgroundPrevious=g_backgroundCurrent;g_backgroundCurrent=g_backgroundTarget;
    g_backgroundSince=SDL_GetTicks();
  }
  const Uint32 elapsed=SDL_GetTicks()-g_backgroundSince;
  const Uint8 alpha=!g_uiAnimations||elapsed>=300?255:(Uint8)(elapsed*255/300);
  if(alpha==255) g_backgroundPrevious.clear();
  else g_interactionAnimationUntil=SDL_GetTicks()+100;
  drawBackgroundArtwork(g_backgroundPrevious,255);
  drawBackgroundArtwork(g_backgroundCurrent,alpha);
  fillRect(0,0,SW,SH,{0,0,0,25});
  drawGradient({0,0,SW*2/3,SH},{0,0,0,120},{0,0,0,0},true);
  drawGradient({0,SH/2,SW,SH-SH/2},{0,0,0,0},{0,0,0,220});
}

static bool promptTextMode(const char *header, const char *initial, char *out, size_t outSize,
                           bool password, bool allowEmpty,
                           const char *subText=nullptr, const char *guideText=nullptr) {
  SwkbdConfig kbd;
  out[0] = 0;
  if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
  if(password) swkbdConfigMakePresetPassword(&kbd); else swkbdConfigMakePresetDefault(&kbd);
  if (header) swkbdConfigSetHeaderText(&kbd, header);
  if (subText) swkbdConfigSetSubText(&kbd, subText);
  if (guideText) swkbdConfigSetGuideText(&kbd, guideText);
  if (initial && *initial) swkbdConfigSetInitialText(&kbd, initial);
  swkbdConfigSetStringLenMax(&kbd, (u32)(outSize - 1));
  Result rc = swkbdShow(&kbd, out, outSize);
  swkbdClose(&kbd);
  return R_SUCCEEDED(rc) && (allowEmpty || out[0]);
}
static bool promptText(const char *header, const char *initial, char *out, size_t outSize) {
  return promptTextMode(header,initial,out,outSize,false,false);
}

static void beginScreenFx(){ g_fxT = SDL_GetTicks(); g_footHits.clear(); g_libraryTriggers={}; }
static void drawFadeIn(){
  if(!g_uiAnimations) return;
  const int D = 160; int el = (int)(SDL_GetTicks() - g_fxT);
  if (el < D) fillRect(0,0,SW,SH,(SDL_Color){0,0,0,(Uint8)(200*(D-el)/D)});
}

// Where a page's content goes: below the header, beside the categories in the settings.
static SDL_FRect pagePanel(){
  const float x=ui::Margin()+(g_rail?ui::RailWidth()+ui::RAIL_GAP:0);
  return {x,ui::TOP,SW-ui::Margin()-x,SH-ui::TOP-ui::FOOTER_HEIGHT-22};
}
static SDL_FRect drawPageFrame(const std::string &title,const std::string &detail,const std::string &context){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  if(!g_rail) ui::PageHeader(title,detail,context);
  else {
    std::vector<ui::Category> categories=g_rail->categories;
    for(ui::Category &category:categories) category.label=uiText(category.label.c_str());
    if(g_rail->depth>1) ui::PageHeader(title,categories[g_rail->selected].label,context);
    else ui::PageHeader(tr("Settings"),uiText(g_rail->detail.c_str()),context);
    ui::DrawCategories(categories,g_rail->selected,g_rail->focused);
  }
  return pagePanel();
}

// What an event does to the settings' categories: nothing, something, or the page has to close.
enum class RailInput { Page, Handled, Leave };
static RailInput railInput(const SDL_Event &event,TouchKind touch,int x,int y,bool leftChangesValue){
  if(!g_rail) return RailInput::Page;
  Rail &rail=*g_rail;
  const int count=(int)rail.categories.size();
  const auto show=[&](int index){ rail.jump=(index+count)%count; return RailInput::Leave; };
  if(touch==TOUCH_TAP){
    for(int index=0;index<count;index++){
      if(!ui::Contains(ui::CategoryRect(index,count),(float)x,(float)y)) continue;
      uiAudioPlay(UiSound::Navigate);
      rail.focused=false;
      return index==rail.selected&&rail.depth<=1?RailInput::Handled:show(index);
    }
    const SDL_FRect panel=pagePanel();
    if(ui::Contains(panel,(float)x,(float)y)) rail.focused=false;
    return RailInput::Page;
  }
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return RailInput::Page;
  const int button=event.cbutton.button;
  if(button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER) return show(rail.selected-1);
  if(button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) return show(rail.selected+1);
  if(rail.focused){
    if(button==SDL_CONTROLLER_BUTTON_DPAD_UP) return show(rail.selected-1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) return show(rail.selected+1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||button==BTN_CONFIRM) rail.focused=false;
    else if(button==BTN_X&&rail.info) rail.info(rail.selected);
    else if(button==BTN_CANCEL){ rail.left=true; return RailInput::Leave; }
    return RailInput::Handled;
  }
  if((button==BTN_CANCEL&&rail.depth<=1)||(button==SDL_CONTROLLER_BUTTON_DPAD_LEFT&&!leftChangesValue)){
    rail.focused=true;
    return RailInput::Handled;
  }
  return RailInput::Page;
}

static void drawPageHints(const std::vector<FootItem> &items){
  if(!g_rail||!g_rail->focused) drawFooterHints(items);
  else if(g_rail->info) drawFooterHints({{"A","Open"},{"X","Info"},{"B","Back"}});
  else drawFooterHints({{"A","Open"},{"B","Back"}});
}

static void drawRows(ui::List &list,int selection,const std::function<ui::Row(int)> &row){
  list.Draw(g_rail&&g_rail->focused?-1:selection,row);
}

// What an event does on a page of rows. Moves the selection by itself.
struct RowInput {
  enum Kind { None, Back, Choose, Step, Button } kind=None;
  int value=0;   // the direction of Step, or the controller button
};
static RowInput rowInput(const SDL_Event &event,const ui::List &list,int count,int &sel,
                         const std::function<ui::Row(int)> &row){
  pumpStick(event);
  int x=0,y=0;
  const TouchKind touch=touchFeed(event,&x,&y);
  const ui::Row current=count?row(sel):ui::Row{};
  const bool stepped=count&&current.kind==ui::Row::Stepped&&current.enabled;
  switch(railInput(event,touch,x,y,stepped)){
    case RailInput::Leave: return {RowInput::Back};
    case RailInput::Handled: return {};
    case RailInput::Page: break;
  }
  if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
    const int previous=sel;
    sel=std::clamp(sel+(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps,0,std::max(0,count-1));
    if(sel!=previous) uiAudioPlay(UiSound::Navigate);
    return {};
  }
  if(touch==TOUCH_TAP){
    if(y<ui::TOP-8) return {RowInput::Back};
    const int hit=list.Hit((float)x,(float)y);
    if(hit<0) return {};
    sel=hit;
    const ui::Row item=row(hit);
    if(!item.enabled) return {};
    uiAudioPlay(UiSound::Confirm);
    const int arrow=list.HitArrow(item,(float)x);
    return arrow?RowInput{RowInput::Step,arrow}:RowInput{RowInput::Choose};
  }
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return {};
  const int button=event.cbutton.button;
  switch(button){
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
      for(int step=0;step<count;step++){
        sel=(sel+(button==SDL_CONTROLLER_BUTTON_DPAD_UP?count-1:1))%count;
        if(row(sel).enabled) break;
      }
      return {};
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
      return stepped?RowInput{RowInput::Step,button==SDL_CONTROLLER_BUTTON_DPAD_LEFT?-1:1}:RowInput{};
    case BTN_CONFIRM: return count&&current.enabled?RowInput{RowInput::Choose}:RowInput{};
    case BTN_CANCEL: return {RowInput::Back};
    default: return {RowInput::Button,button};
  }
}

struct FileClipboard {
  std::string path;
  bool move=false;
};
static FileClipboard g_fileClipboard;

static bool filesystemRoot(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t colon=normalized.find(':');
  if(colon==std::string::npos) return normalized=="/";
  for(size_t i=colon+1;i<normalized.size();i++) if(normalized[i]!='/') return false;
  return true;
}

static std::string parentFolder(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  if(filesystemRoot(normalized)) return {};
  size_t slash=normalized.find_last_of('/');
  if(slash==std::string::npos) return {};
  size_t colon=normalized.find(':');
  if(colon!=std::string::npos && slash<=colon+1) return normalized.substr(0,colon+2);
  return normalized.substr(0,slash);
}

static std::string fileNameOf(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t slash=normalized.find_last_of('/');
  return slash==std::string::npos?normalized:normalized.substr(slash+1);
}

static std::string humanBytes(uint64_t value) {
  static const char *units[]={"B","KiB","MiB","GiB","TiB"};
  double amount=(double)value;
  size_t unit=0;
  while(amount>=1024.0&&unit+1<sizeof(units)/sizeof(*units)){ amount/=1024.0; unit++; }
  char text[64];
  snprintf(text,sizeof(text),unit==0?"%.0f %s":"%.1f %s",amount,units[unit]);
  return text;
}

static std::string deviceOf(const std::string &path) {
  size_t colon=path.find(':');
  return foldedKey(colon==std::string::npos?std::string{}:path.substr(0,colon));
}

static bool pathAtOrBelow(const std::string &path,const std::string &root) {
  std::string candidate=pathIdentity(path), base=pathIdentity(root);
  if(base.empty()||candidate.size()<base.size()||candidate.compare(0,base.size(),base)!=0) return false;
  if(candidate.size()==base.size()) return true;
  return base.back()=='/'||candidate[base.size()]=='/';
}

static void replaceSavedPathPrefix(const std::string &oldPath,const std::string &newPath) {
  const std::string normalizedOld=normalizeLocationPath(oldPath);
  const std::string normalizedNew=normalizeLocationPath(newPath);
  const std::string oldIdentity=pathIdentity(normalizedOld);
  auto replace=[&](std::vector<std::string> &paths){
    for(auto &path:paths){
      const std::string normalizedPath=normalizeLocationPath(path);
      const std::string identity=pathIdentity(normalizedPath);
      if(identity==oldIdentity) path=normalizedNew;
      else if(identity.size()>oldIdentity.size() && identity.compare(0,oldIdentity.size(),oldIdentity)==0 && identity[oldIdentity.size()]=='/')
        path=normalizeLocationPath(normalizedNew+normalizedPath.substr(normalizedOld.size()));
    }
  };
  auto sources=loadGameSources(); replace(sources); saveGameSources(sources);
  auto favorites=loadFavoriteFolders(); replace(favorites); saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty() && pathAtOrBelow(g_fileClipboard.path,normalizedOld)){
    const std::string clipboardPath=normalizeLocationPath(g_fileClipboard.path);
    g_fileClipboard.path=normalizeLocationPath(normalizedNew+clipboardPath.substr(normalizedOld.size()));
  }
  g_rescanAfterSettings=true;
}

// A removed SMB share's game folders and pinned folders go with it.
static void removeSavedPathsBelow(const std::string &root) {
  auto sources=loadGameSources();
  sources.erase(std::remove_if(sources.begin(),sources.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),sources.end());
  saveGameSources(sources);
  auto favorites=loadFavoriteFolders();
  favorites.erase(std::remove_if(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),favorites.end());
  saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty()&&pathAtOrBelow(g_fileClipboard.path,root)) g_fileClipboard={};
  g_rescanAfterSettings=true;
}

static bool validEntryName(const std::string &name) {
  if(name.empty()||name=="."||name==".."||name.size()>255) return false;
  for(unsigned char c:name) if(c<' '||c=='/'||c=='\\'||c==':') return false;
  return true;
}

static bool removeTreeInternal(const std::string &path) {
  if(filesystemRoot(path)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0) return errno==ENOENT;
  if(S_ISREG(st.st_mode)||S_ISLNK(st.st_mode)) return remove(path.c_str())==0;
  if(!S_ISDIR(st.st_mode)) return false;
  DIR *dir=opendir(path.c_str()); if(!dir) return false;
  bool ok=true; struct dirent *entry;
  while(ok&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=removeTreeInternal(join(path,entry->d_name));
  }
  if(closedir(dir)!=0) ok=false;
  return ok&&rmdir(path.c_str())==0;
}

struct TransferState {
  std::atomic<uint64_t> total{0};
  std::atomic<uint64_t> done{0};
  std::string current,error;
  std::vector<unsigned char> buffer=std::vector<unsigned char>(1<<18);
  std::mutex detailMutex;
  std::atomic<bool> cancelled{false};
};

static void setTransferDetail(TransferState &state,const std::string &current,const std::string &error={}) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  if(!current.empty()) state.current=current;
  if(!error.empty()) state.error=error;
}

static std::string transferError(TransferState &state) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  return state.error;
}

// What is being done, on an otherwise empty screen.
static void drawStatus(const std::string &title,const std::string &detail,double progress=-1,const std::string &extra={}){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  constexpr float inset=40;
  const float width=ui::PopupWidth(840);
  const float height=150+(progress>=0?46:0)+(extra.empty()?0:34);
  const float x=(SW-width)/2,y=std::round((SH-height)/2);
  ui::Round({x,y,width,height},22,ui::TILE);
  ui::Line({x+inset,y+34,width-inset*2,40},title,27,ui::INK,0,true,true);
  ui::Line({x+inset,y+84,width-inset*2,32},detail,20,ui::SOFT,0,true);
  float bottom=y+140;
  if(progress>=0){
    ui::Progress({x+inset,bottom,width-inset*2,12},progress);
    bottom+=30;
  }
  ui::Line({x+inset,bottom-4,width-inset*2,28},extra,18,ui::SOFT,0);
}

static bool transferFrame(TransferState &state) {
  if(!beginUiFrame()){ state.cancelled.store(true); return false; }
  SDL_Event event;
  while(pollUiEvent(event)){
    pumpStick(event);
    int tx=0,ty=0;
    touchFeed(event,&tx,&ty);
    if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) state.cancelled.store(true);
  }
  std::string current;
  { std::lock_guard<std::mutex> lock(state.detailMutex); current=state.current; }
  const uint64_t done=state.done.load(std::memory_order_relaxed);
  const uint64_t total=state.total.load(std::memory_order_relaxed);
  const uint64_t progress=total?std::min(done,total):0;
  char text[96];
  snprintf(text,sizeof(text),"%d%%  -  %.1f / %.1f MiB",total?(int)(progress*100/total):0,done/1048576.0,total/1048576.0);
  const bool cancelled=state.cancelled.load();
  drawStatus(uiText("File transfer"),cancelled?uiText("Cancelling..."):current,total?(double)progress/total:0.0,text);
  if(!cancelled) drawFooterHints({{"B","Cancel"}});
  SDL_RenderPresent(g_ren);
  return !cancelled;
}

static bool measureTree(const std::string &path,TransferState &state) {
  if(state.cancelled.load(std::memory_order_relaxed)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)){ state.total.fetch_add((uint64_t)st.st_size,std::memory_order_relaxed); return true; }
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  DIR *dir=opendir(path.c_str()); if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=measureTree(join(path,entry->d_name),state);
  }
  if(closedir(dir)!=0) ok=false;
  return ok;
}

static bool copyFileAtomic(const std::string &source,const std::string &destination,TransferState &state) {
  setTransferDetail(state,fileNameOf(source));
  const std::string partial=destination+".nx-part", backup=destination+".nx-old";
  remove(partial.c_str());
  FILE *input=fopen(source.c_str(),"rb");
  if(!input){ setTransferDetail(state,{},"Could not open the source file"); return false; }
  FILE *output=fopen(partial.c_str(),"wb");
  if(!output){ fclose(input); setTransferDetail(state,{},"Could not create the destination file"); return false; }
  bool ok=true;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)){
    size_t count=fread(state.buffer.data(),1,state.buffer.size(),input);
    if(count){
      if(fwrite(state.buffer.data(),1,count,output)!=count){ setTransferDetail(state,{},"Write failed; check free space and permissions"); ok=false; break; }
      state.done.fetch_add(count,std::memory_order_relaxed);
    }
    if(count<state.buffer.size()){
      if(ferror(input)){ setTransferDetail(state,{},"Read failed"); ok=false; }
      break;
    }
  }
  if(state.cancelled.load()) ok=false;
  if(ok&&fflush(output)!=0){ setTransferDetail(state,{},"Could not flush the destination file"); ok=false; }
  if(ok&&fsync(fileno(output))!=0){ setTransferDetail(state,{},"Could not commit the destination file"); ok=false; }
  if(fclose(input)!=0&&ok){ setTransferDetail(state,{},"Could not close the source file"); ok=false; }
  if(fclose(output)!=0&&ok){ setTransferDetail(state,{},"Could not close the destination file"); ok=false; }
  if(!ok||state.cancelled.load()){ remove(partial.c_str()); return false; }
  struct stat destinationStat{}; bool existed=stat(destination.c_str(),&destinationStat)==0;
  if(existed){
    struct stat backupStat{};
    if(lstat(backup.c_str(),&backupStat)==0){ setTransferDetail(state,{},"A previous backup file blocks this operation"); remove(partial.c_str()); return false; }
    if(rename(destination.c_str(),backup.c_str())!=0){ setTransferDetail(state,{},"Could not preserve the existing destination"); remove(partial.c_str()); return false; }
  }
  if(rename(partial.c_str(),destination.c_str())!=0){
    if(existed) rename(backup.c_str(),destination.c_str());
    setTransferDetail(state,{},"Could not finalize the copied file"); remove(partial.c_str()); return false;
  }
  if(existed) remove(backup.c_str());
  return true;
}

static bool copyTree(const std::string &source,const std::string &destination,TransferState &state) {
  struct stat st{};
  if(lstat(source.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)) return copyFileAtomic(source,destination,state);
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  if(mkdir(destination.c_str(),0777)!=0){ setTransferDetail(state,{},"Could not create a destination folder"); return false; }
  DIR *dir=opendir(source.c_str());
  if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load()&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=copyTree(join(source,entry->d_name),join(destination,entry->d_name),state);
  }
  if(closedir(dir)!=0&&ok){ setTransferDetail(state,{},"Could not close a source folder"); ok=false; }
  return ok&&!state.cancelled.load();
}

static bool enoughFreeSpace(const std::string &folder,uint64_t bytes) {
  struct statvfs info{};
  if(statvfs(folder.c_str(),&info)!=0||!info.f_frsize) return true;
  return bytes<=static_cast<uint64_t>(info.f_bavail)*info.f_frsize;
}

static bool executePaste(const std::string &folder) {
  if(g_fileClipboard.path.empty()) return false;
  struct stat sourceStat{};
  if(lstat(g_fileClipboard.path.c_str(),&sourceStat)!=0){ modalMessageStatic("Paste failed",{"The copied item is no longer available."}); g_fileClipboard={}; return false; }
  const std::string destination=join(folder,fileNameOf(g_fileClipboard.path));
  if(pathIdentity(destination)==pathIdentity(g_fileClipboard.path) ||
     (S_ISDIR(sourceStat.st_mode)&&pathAtOrBelow(destination,g_fileClipboard.path))){
    modalMessageStatic("Paste failed",{"The destination cannot be inside the source."}); return false;
  }
  struct stat destinationStat{}; bool destinationExists=lstat(destination.c_str(),&destinationStat)==0;
  if(destinationExists&&S_ISDIR(sourceStat.st_mode)){
    modalMessage(uiText("Folder already exists").c_str(),{uiText("Choose another destination or rename the folder first."),destination}); return false;
  }
  if(destinationExists&&!S_ISREG(destinationStat.st_mode)){
    modalMessageStatic("Paste failed",{"The destination is not a regular file."}); return false;
  }
  if(destinationExists&&!confirmBox(uiText("Replace existing file?").c_str(),{fileNameOf(destination),"",uiText("The existing file will be replaced.")})) return false;

  bool sameDevice=deviceOf(g_fileClipboard.path)==deviceOf(destination);
  if(g_fileClipboard.move&&sameDevice){
    const std::string backup=destination+".nx-old";
    bool preserved=false;
    if(destinationExists){
      struct stat backupStat{};
      if(lstat(backup.c_str(),&backupStat)==0||rename(destination.c_str(),backup.c_str())!=0){ modalMessageStatic("Move failed",{"Could not preserve the existing destination."}); return false; }
      preserved=true;
    }
    if(rename(g_fileClipboard.path.c_str(),destination.c_str())==0){
      if(preserved) remove(backup.c_str());
      replaceSavedPathPrefix(g_fileClipboard.path,destination);
      g_fileClipboard={}; toastStatic("Move complete"); return true;
    }
    if(preserved) rename(backup.c_str(),destination.c_str());
  }

  TransferState state;
  setTransferDetail(state,"Preparing transfer...");
  bool ok=false;
  std::atomic<bool> complete{false};
  setLauncherCpuBoost(true);
  std::thread worker([&](){
    ok=measureTree(g_fileClipboard.path,state);
    if(ok&&!state.cancelled.load()&&!enoughFreeSpace(folder,state.total.load(std::memory_order_relaxed))){
      setTransferDetail(state,{},"The destination does not have enough available space");
      ok=false;
    }
    if(ok&&!state.cancelled.load()){
      setTransferDetail(state,fileNameOf(g_fileClipboard.path));
      ok=copyTree(g_fileClipboard.path,destination,state);
    }
    complete.store(true,std::memory_order_release);
  });
  while(!complete.load(std::memory_order_acquire)){
    transferFrame(state);
    waitForNextFrame();
  }
  worker.join();
  setLauncherCpuBoost(false);
  if(!ok&&S_ISDIR(sourceStat.st_mode)) removeTreeInternal(destination);
  if(ok&&g_fileClipboard.move){
    if(removeTreeInternal(g_fileClipboard.path)) replaceSavedPathPrefix(g_fileClipboard.path,destination);
    else { modalMessageStatic("Move incomplete",{"The copy completed, but the original could not be removed completely.","Review both locations before trying again."}); ok=false; }
  }
  if(ok){ g_rescanAfterSettings=true; if(g_fileClipboard.move) g_fileClipboard={}; toastStatic("Transfer complete"); }
  else if(state.cancelled.load()){ toastStatic("Transfer cancelled"); }
  else { std::string error=transferError(state); modalMessage(uiText("Transfer failed").c_str(),{error.empty()?uiText("The file transfer could not be completed."):error}); }
  return ok;
}

static void drawBusyTaskFrame(const std::string &title,const std::string &detail,bool cancellable,bool cancelled){
  const std::string note=uiText(cancelled?"Cancelling at the next safe point...":
                                "Do not remove the active storage device or close ARMSX2-nx.");
  drawStatus(uiText(title.c_str()),detail.empty()?uiText("Working"):detail,-1,note);
  if(cancellable&&!cancelled) drawFooterHints({{"B","Cancel"}});
}

static void runBusyTask(const std::string &title,const std::string &detail,
                        const std::function<void()> &task,std::atomic_bool *cancel=nullptr) {
  std::atomic_bool complete{false};
  setLauncherCpuBoost(true);
  std::thread worker([&]{ task(); complete.store(true,std::memory_order_release); wakeUi(0x42555359); });
  while(!complete.load(std::memory_order_acquire)){
    if(!beginUiFrame()){ if(cancel) cancel->store(true,std::memory_order_release); waitForNextFrame(); continue; }
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      if(cancel&&event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL)
        cancel->store(true,std::memory_order_release);
    }
    drawBusyTaskFrame(title,detail,cancel!=nullptr,cancel&&cancel->load(std::memory_order_acquire));
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
  worker.join();
  setLauncherCpuBoost(false);
}

static bool mountSmbInteractive(const SwitchStorage::SmbShare &share) {
  std::atomic_bool cancel{false};
  bool mounted=false;
  std::string error;
  runBusyTask("Connecting SMB share",share.name.empty()?share.share:share.name,
              [&]{ mounted=SwitchStorage::MountSmb(share,&error,&cancel); },&cancel);
  if(!mounted&&!cancel.load(std::memory_order_acquire))
    modalMessage(uiText("SMB connection failed").c_str(),{share.name,error});
  if(mounted) g_rescanAfterSettings=true;
  return mounted;
}

static bool editSmbShare(SwitchStorage::SmbShare &share,bool creating) {
  const SettingsPage open;
  SwitchStorage::SmbShare edited=share;
  constexpr int fieldCount=7,saveRow=7,totalRows=8;
  int sel=0;
  bool done=false,saved=false;
  beginScreenFx();

  auto cleanServer=[&](){
    edited.server=trim(edited.server);
    if(edited.server.rfind("smb://",0)==0) edited.server.erase(0,6);
    while(!edited.server.empty()&&edited.server.back()=='/') edited.server.pop_back();
  };
  auto cleanShare=[&](){
    std::string combined=trim(edited.share);
    if(!edited.path.empty()) combined+="/"+edited.path;
    std::replace(combined.begin(),combined.end(),'\\','/');
    while(!combined.empty()&&combined.front()=='/') combined.erase(combined.begin());
    while(!combined.empty()&&combined.back()=='/') combined.pop_back();
    std::string normalized; bool slash=false;
    for(char value:combined){
      if(value=='/'){ if(slash) continue; slash=true; }
      else slash=false;
      normalized+=value;
    }
    size_t separator=normalized.find('/');
    edited.share=trim(normalized.substr(0,separator));
    edited.path=separator==std::string::npos?std::string{}:trim(normalized.substr(separator+1));
  };
  auto sharedFolder=[&](){ return edited.path.empty()?edited.share:edited.share+"/"+edited.path; };
  auto validate=[&](){
    edited.name=trim(edited.name); cleanServer(); cleanShare();
    if(edited.name.empty()){ modalMessageStatic("Display name required",{"Enter a name used to identify this share in ARMSX2-nx."}); return false; }
    if(edited.server.empty()||edited.server.find('/')!=std::string::npos||edited.server.find('\\')!=std::string::npos){
      modalMessageStatic("Invalid SMB server",{"Enter only a host name or IP address.","Example: 192.168.1.20"}); return false;
    }
    bool invalidPath=edited.share.empty()||edited.share.find(':')!=std::string::npos;
    size_t start=0;
    while(!invalidPath&&start<=edited.path.size()){
      size_t slash=edited.path.find('/',start);
      std::string component=trim(edited.path.substr(start,slash==std::string::npos?std::string::npos:slash-start));
      if((component.empty()&&!edited.path.empty())||component=="."||component==".."||component.find(':')!=std::string::npos) invalidPath=true;
      if(slash==std::string::npos) break;
      start=slash+1;
    }
    if(invalidPath){
      modalMessageStatic("Invalid SMB share",{"Enter a share name, optionally followed by folders.","Do not include a drive letter or smb:// prefix."}); return false;
    }
    return true;
  };
  auto editField=[&](int index){
    char value[256]; bool accepted=false;
    if(index==0) accepted=promptTextMode("SMB display name",edited.name.c_str(),value,sizeof(value),false,false,
      "Friendly name shown in the ARMSX2-nx file browser.","Example: Living room NAS");
    else if(index==1) accepted=promptTextMode("Server or IP address",edited.server.c_str(),value,sizeof(value),false,false,
      "Enter the network host only. Do not include smb:// or a folder.","Example: 192.168.1.20 or NAS.local");
    else if(index==2){ std::string folder=sharedFolder(); accepted=promptTextMode("Shared folder",folder.c_str(),value,sizeof(value),false,false,
      "Enter the share and an optional folder path inside it.","Nested folders are supported."); }
    else if(index==3) accepted=promptTextMode("Username",edited.user.c_str(),value,sizeof(value),false,true,
      "Account used by the SMB server. Leave blank for guest access.","Leave blank for guest");
    else if(index==4) accepted=promptTextMode("Password",edited.password.c_str(),value,sizeof(value),true,true,
      "Password for the SMB account. It is stored in launcher.ini.","Leave blank when no password is required");
    else if(index==5) accepted=promptTextMode("Workgroup",edited.domain.c_str(),value,sizeof(value),false,true,
      "Usually optional on a home network.","Example: WORKGROUP, or leave blank");
    if(!accepted) return;
    if(index==0) edited.name=value;
    else if(index==1){ edited.server=value; cleanServer(); }
    else if(index==2){ edited.share=value; edited.path.clear(); cleanShare(); }
    else if(index==3) edited.user=value;
    else if(index==4) edited.password=value;
    else if(index==5) edited.domain=value;
    beginScreenFx();
  };
  auto activate=[&](){
    if(sel<6) editField(sel);
    else if(sel==6) edited.autoMount=!edited.autoMount;
    else if(validate()){
      if(creating){
        std::unordered_set<std::string> ids;
        for(const auto &existing:loadSmbSharesFromStore()) ids.insert(existing.id);
        uint64_t seed=armGetSystemTick();
        do { char id[17]; snprintf(id,sizeof(id),"%08llx",(unsigned long long)(seed&0xffffffffULL)); edited.id=id; seed=seed*6364136223846793005ULL+1; } while(ids.count(edited.id));
      }
      share=std::move(edited); saved=true; done=true;
    }
  };

  static const char *labels[totalRows]={"Display name","Server / IP address","Shared folder","Username","Password",
                                        "Workgroup","Connect at startup",""};
  const auto row=[&](int index){
    const std::string values[fieldCount-1]={
      edited.name.empty()?uiText("Not set"):edited.name,
      edited.server.empty()?uiText("Not set"):edited.server,
      edited.share.empty()?uiText("Not set"):sharedFolder(),
      edited.user.empty()?uiText("Guest"):edited.user,
      edited.password.empty()?uiText("Not set"):std::string(std::min<size_t>(16,edited.password.size()),'*'),
      edited.domain.empty()?uiText("Optional"):edited.domain
    };
    ui::Row item;
    item.label=tr(index==saveRow?(creating?"Connect and save":"Save changes"):labels[index]);
    if(index==saveRow) item.icon=ui::Icon::Check;
    else if(index==fieldCount-1){ item.kind=ui::Row::Toggle; item.on=edited.autoMount; }
    else { item.kind=ui::Row::Opens; item.value=values[index]; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText(creating?"Add SMB network share":"Edit SMB network share"),edited.name);
    list.Layout(panel,totalRows,{{0,""},{saveRow,""}});
    drawRows(list,sel,row);
    static const char *help[totalRows]={
      "A friendly name shown only in ARMSX2-nx.","The host name or IP of your SMB server.","The share name and optional folder path.",
      "Leave blank when the share allows guests.","The password for the selected account.","Usually optional on home networks.",
      "Reconnect this share when the launcher opens.","Validate the fields and connect to the share."
    };
    const SDL_FRect &rows=list.PanelRect();
    ui::Line({rows.x+30,rows.y+rows.h+14,rows.w-60,30},tr(help[sel]),18,ui::SOFT);
    const std::string address="smb://"+(edited.server.empty()?std::string("server"):edited.server)+"/"+
                              (edited.share.empty()?std::string("share"):sharedFolder());
    ui::Line({rows.x+30,rows.y+rows.h+44,rows.w-60,30},address,18,ui::BLUE,-1,true);
  });
  while(!done){
    if(!beginUiFrame()||railLeaving()) break;
    SDL_Event event; navRepeat();
    while(!done&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,totalRows,sel,row);
      if(input.kind==RowInput::Back) done=true;
      else if(input.kind==RowInput::Choose) activate();
    }
    g_page();
    drawPageHints({{"A",sel==saveRow?"Save":sel==fieldCount-1?"Change":"Edit"},{"B","Cancel"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
  return saved;
}

static void networkSharesScreen() {
  // (an automatic connection must not race the edits to the same share)
  stopAutoMountShares();
  struct RestartAutoMount { ~RestartAutoMount(){ startAutoMountShares(); } } restartAutoMount;
  const SettingsPage open;
  int sel=0;
  auto shares=loadSmbSharesFromStore();
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=uiText("Add SMB share"); item.icon=ui::Icon::Plus; return item; }
    const auto &share=shares[index-1];
    const bool mounted=SwitchStorage::IsSmbMounted(share.id);
    item.label=share.name+"  -  smb://"+share.server+"/"+share.share+(share.path.empty()?std::string{}:"/"+share.path);
    item.icon=ui::Icon::Network;
    item.kind=ui::Row::Opens;
    item.value=uiText(mounted?"Connected":share.autoMount?"Disconnected - auto":"Disconnected");
    if(mounted) item.valueColor=ui::GOOD;
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("SMB network shares"),{},
        std::to_string(shares.size())+" "+uiText(shares.size()==1?"saved share":"saved shares"));
    list.Layout(panel,1+(int)shares.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)shares.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(shares.size()>=8){ toastStatic("Maximum of 8 SMB shares"); continue; }
        SwitchStorage::SmbShare share;
        if(editSmbShare(share,true)){
          shares.push_back(share); saveSmbShares(shares);
          mountSmbInteractive(share);
          sel=(int)shares.size(); rebuild=true;
        }
        continue;
      }
      auto &share=shares[sel-1]; const bool mounted=SwitchStorage::IsSmbMounted(share.id);
      const char *actions[]={mounted?"Disconnect":"Connect","Edit","Toggle connect at startup","Remove"};
      const int action=dropdown(list.RowRect(sel),actions,4,-1,true);
      if(action==0){
        if(mounted) SwitchStorage::UnmountSmb(share.id);
        else mountSmbInteractive(share);
        rebuild=true;
      } else if(action==1){
        SwitchStorage::SmbShare edited=share;
        if(editSmbShare(edited,false)){
          const bool reconnect=mounted||edited.autoMount;
          SwitchStorage::UnmountSmb(share.id); share=std::move(edited); saveSmbShares(shares);
          if(reconnect) mountSmbInteractive(share);
          rebuild=true;
        }
      } else if(action==2){ share.autoMount=!share.autoMount; saveSmbShares(shares); rebuild=true; }
      else if(action==3&&confirmBox(uiText("Remove SMB share?").c_str(),{share.name,"",uiText("Saved folders on this share will also be removed.")},"Remove")){
        const std::string root=SwitchStorage::SmbRootPath(share.id); SwitchStorage::UnmountSmb(share.id);
        shares.erase(shares.begin()+sel-1); saveSmbShares(shares); removeSavedPathsBelow(root);
        sel=std::max(0,sel-1); rebuild=true;
      }
    }
    if(rebuild){ shares=loadSmbSharesFromStore(); sel=std::clamp(sel,0,(int)shares.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

enum class BrowserMode { SelectFolder, SelectFile, SelectCard, Manage };
enum class BrowserItemKind { Use, Up, Paste, Favorite, Directory, File, Location, Smb, ManageSmb };
struct BrowserItem {
  std::string label,path;
  BrowserItemKind kind=BrowserItemKind::File;
  bool directory=false;
  std::string value;
  BrowserItem(std::string itemLabel,std::string itemPath,BrowserItemKind itemKind,
              bool isDirectory,std::string itemValue)
      : label(std::move(itemLabel)),path(std::move(itemPath)),kind(itemKind),directory(isDirectory),
        value(std::move(itemValue)) {}
};

static bool onSmbShare(const std::string &path) {
  for(const auto &share:loadSmbSharesFromStore())
    if(pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id))) return true;
  return false;
}

// False when the path is on a share that could not be connected.
static bool ensurePathMounted(const std::string &path) {
  for(const auto &share:loadSmbSharesFromStore()){
    if(!pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id))) continue;
    return SwitchStorage::IsSmbMounted(share.id)||mountSmbInteractive(share);
  }
  return true;
}

// A game folder or pinned folder on a share: the share connects at startup from then on.
static void ensureSavedPathMountedAtStartup(const std::string &path) {
  auto shares=loadSmbSharesFromStore();
  bool changed=false;
  for(auto &share:shares){
    if(pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id))&&!share.autoMount){
      share.autoMount=true;
      changed=true;
    }
  }
  if(changed) saveSmbShares(shares);
}

// A PS2 executable named as on the discs (SLUS_216.21), which has no .elf.
static bool discExecutableName(std::string_view name) {
  if(name.size()!=11||name[4]!='_'||name[8]!='.') return false;
  for(size_t i=0;i<name.size();i++){
    if(i==4||i==8) continue;
    if(i<4?!std::isalpha((unsigned char)name[i]):!std::isdigit((unsigned char)name[i])) return false;
  }
  return true;
}

// networkShares: the SMB shares among the locations (not for the cores' own files, such as the BIOS: a core connects only
// the shares its game and boot ELF are on).
static std::vector<BrowserItem> browserItems(const std::string &current,BrowserMode mode,bool &opened,
                                              std::string_view extensions,bool networkShares) {
  std::vector<BrowserItem> items; opened=true;
  if(current.empty()){
    items.push_back({uiText("SD card"),"sdmc:/",BrowserItemKind::Location,true,""});
#ifndef __SWITCH2__
    for(const auto &drive:usbDrives())
      items.push_back({uiText("USB drive")+(drive.product.empty()?"":" - "+drive.product),drive.root,BrowserItemKind::Location,true,drive.detail});
#endif
    if(networkShares) for(const auto &share:loadSmbSharesFromStore()){
      bool mounted=SwitchStorage::IsSmbMounted(share.id);
      items.push_back({share.name.empty()?share.share:share.name,SwitchStorage::SmbBrowsePath(share),BrowserItemKind::Smb,true,
                       uiText(mounted?"Connected":"Disconnected")});
    }
    for(const auto &favorite:loadFavoriteFolders())
      if(networkShares||!onSmbShare(favorite))
        items.push_back({favorite,favorite,BrowserItemKind::Location,true,uiText("Pinned")});
    if(networkShares) items.push_back({uiText("SMB network shares"),"",BrowserItemKind::ManageSmb,true,""});
    return items;
  }
  if(mode==BrowserMode::SelectFolder) items.push_back({uiText("Use this folder"),current,BrowserItemKind::Use,true,current});
  if(mode==BrowserMode::SelectCard&&current!="sdmc:/")
    items.push_back({uiText("Use this folder as a memory card"),current,BrowserItemKind::Use,true,current});
  if(mode==BrowserMode::Manage&&!g_fileClipboard.path.empty())
    items.push_back({uiText("Paste here"),current,BrowserItemKind::Paste,true,
                     uiText(g_fileClipboard.move?"Move":"Copy")+" "+fileNameOf(g_fileClipboard.path)});
  if(mode==BrowserMode::Manage){
    auto favorites=loadFavoriteFolders();
    bool pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(current); });
    items.push_back({uiText(pinned?"Unpin folder":"Pin folder"),current,BrowserItemKind::Favorite,true,""});
  }
  items.push_back({uiText("Parent folder"),parentFolder(current),BrowserItemKind::Up,true,""});
  DIR *dir=opendir(current.c_str());
  if(!dir){ opened=false; return items; }
  std::vector<BrowserItem> entries; struct dirent *entry;
  while((entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    std::string path=join(current,entry->d_name); struct stat info{};
    if(stat(path.c_str(),&info)!=0) continue;
    bool directory=S_ISDIR(info.st_mode);
    if(!directory&&mode==BrowserMode::SelectFolder) continue;
    if(!directory&&(mode==BrowserMode::SelectFile||mode==BrowserMode::SelectCard)&&!extensions.empty()){
      const size_t dot=path.find_last_of('.');
      std::string extension=dot==std::string::npos?std::string{}:path.substr(dot);
      std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char value){return (char)std::tolower(value);});
      const std::string extensionList=","+std::string(extensions)+",";
      const bool executable=extensionList.find(",.elf,")!=std::string::npos&&discExecutableName(entry->d_name);
      if(!executable&&(extension.empty()||extensionList.find(","+extension+",")==std::string::npos)) continue;
    }
    entries.push_back({std::string(entry->d_name)+(directory?"/":""),path,
                       directory?BrowserItemKind::Directory:BrowserItemKind::File,directory,
                       directory?"":humanBytes((uint64_t)info.st_size)});
  }
  closedir(dir);
  std::sort(entries.begin(),entries.end(),[](const BrowserItem &left,const BrowserItem &right){
    if(left.directory!=right.directory) return left.directory>right.directory;
    return strcasecmp(left.label.c_str(),right.label.c_str())<0;
  });
  items.insert(items.end(),std::make_move_iterator(entries.begin()),std::make_move_iterator(entries.end()));
  return items;
}

// A folder on a share is read behind the busy screen: the network can take a while.
static std::vector<BrowserItem> browserItemsResponsive(const std::string &current,BrowserMode mode,bool &opened,
                                                       std::string_view extensions,bool networkShares) {
  if(current.empty()||!onSmbShare(current)) return browserItems(current,mode,opened,extensions,networkShares);
  std::vector<BrowserItem> items;
  runBusyTask("Reading network folder",current,
              [&]{ items=browserItems(current,mode,opened,extensions,networkShares); });
  return items;
}

static bool toggleFavorite(const std::string &path) {
  auto favorites=loadFavoriteFolders(); std::string identity=pathIdentity(path);
  auto iterator=std::find_if(favorites.begin(),favorites.end(),[&](const std::string &entry){ return pathIdentity(entry)==identity; });
  bool pinned=iterator==favorites.end();
  if(pinned){
    if(favorites.size()>=24){ toastStatic("Maximum of 24 pinned folders"); return false; }
    ensureSavedPathMountedAtStartup(path);
    favorites.push_back(normalizeLocationPath(path));
  }
  else favorites.erase(iterator);
  saveFavoriteFolders(favorites); toastStatic(pinned?"Folder pinned":"Folder unpinned"); return true;
}

// Mirrors the two early-outs in browserActions(): the synthetic rows (Paste,
// Pin, parent, locations) have no menu, and outside Manage mode the menu only
// exists for a folder that can be pinned.
static bool browserHasActions(const BrowserItem &item,BrowserMode mode) {
  if(item.kind!=BrowserItemKind::Directory&&item.kind!=BrowserItemKind::File&&
     item.kind!=BrowserItemKind::Use) return false;
  return mode==BrowserMode::Manage || item.directory;
}

static bool browserActions(const BrowserItem &item,BrowserMode mode,const SDL_FRect &row) {
  if(item.kind!=BrowserItemKind::Directory&&item.kind!=BrowserItemKind::File&&item.kind!=BrowserItemKind::Use) return false;
  std::vector<std::string> labels;
  if(mode==BrowserMode::Manage){ labels={"Copy","Move","Rename"}; }
  bool canPin=item.directory;
  bool pinned=false;
  if(canPin){
    auto favorites=loadFavoriteFolders();
    pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(item.path); });
    labels.push_back(pinned?"Unpin folder":"Pin folder");
  }
  if(labels.empty()) return false;
  std::vector<const char*> choices; for(const auto &label:labels) choices.push_back(label.c_str());
  int action=dropdown(row,choices.data(),(int)choices.size(),-1,true);
  if(action<0) return false;
  if(mode==BrowserMode::Manage&&action==0){ g_fileClipboard={item.path,false}; toastStatic("Copied to clipboard"); return false; }
  if(mode==BrowserMode::Manage&&action==1){ g_fileClipboard={item.path,true}; toastStatic("Move queued"); return false; }
  if(mode==BrowserMode::Manage&&action==2){
    char name[256]; std::string oldName=fileNameOf(item.path);
    if(!promptText("Rename",oldName.c_str(),name,sizeof(name))) return false;
    std::string newName=trim(name);
    if(!validEntryName(newName)){ modalMessageStatic("Invalid name",{"Names cannot contain /, \\, :, or control characters."}); return false; }
    std::string destination=join(parentFolder(item.path),newName); struct stat st{};
    if(lstat(destination.c_str(),&st)==0){ modalMessageStatic("Rename failed",{"An item with that name already exists."}); return false; }
    if(rename(item.path.c_str(),destination.c_str())!=0){ modalMessage(uiText("Rename failed").c_str(),{strerror(errno)}); return false; }
    replaceSavedPathPrefix(item.path,destination); toastStatic("Renamed"); return true;
  }
  if(canPin) return toggleFavorite(item.path);
  return false;
}

static ui::Icon browserIcon(const BrowserItem &item) {
  switch(item.kind){
    case BrowserItemKind::Use: return ui::Icon::Check;
    case BrowserItemKind::Up: return ui::Icon::Back;
    case BrowserItemKind::Paste: return ui::Icon::File;
    case BrowserItemKind::Favorite: return ui::Icon::Star;
    case BrowserItemKind::Directory: return ui::Icon::Folder;
    case BrowserItemKind::Smb: case BrowserItemKind::ManageSmb: return ui::Icon::Network;
    case BrowserItemKind::Location:
      return !filesystemRoot(item.path)?ui::Icon::Star:item.path.rfind("ums",0)==0?ui::Icon::Usb:ui::Icon::Card;
    case BrowserItemKind::File: break;
  }
  return ui::Icon::File;
}

static std::string runFileBrowser(const std::string &start,BrowserMode mode,const char *selectionTitle=nullptr,
                                  std::string_view extensions={},bool networkShares=true) {
  const SettingsPage page;
  std::string current=normalizeLocationPath(start);
  if(!current.empty()&&!ensurePathMounted(current)) current.clear();
  int sel=0;
  std::vector<BrowserItem> items;
  const auto row=[&](int index){
    const BrowserItem &item=items[index];
    ui::Row result;
    result.label=item.label;
    result.value=item.value;
    result.icon=browserIcon(item);
    if(item.directory&&item.kind!=BrowserItemKind::Use&&item.kind!=BrowserItemKind::Paste&&
       item.kind!=BrowserItemKind::Favorite&&item.kind!=BrowserItemKind::Up) result.kind=ui::Row::Opens;
    return result;
  };
  ui::List list;
  const PageScope scope([&]{
    const char *title=selectionTitle?selectionTitle:mode==BrowserMode::Manage?"File manager":"Select folder";
    const SDL_FRect panel=drawPageFrame(uiText(title),{},current.empty()?uiText("Locations"):current);
    const auto entry=std::find_if(items.begin(),items.end(),[](const BrowserItem &item){
      return item.kind==BrowserItemKind::Directory||item.kind==BrowserItemKind::File; });
    std::vector<ui::List::Group> groups{{0,""}};
    if(!current.empty()&&entry!=items.end()&&entry!=items.begin()) groups.push_back({(int)(entry-items.begin()),""});
    list.Layout(panel,(int)items.size(),groups,true);
    drawRows(list,sel,row);
  });
  for(;;){
    bool opened=false; items=browserItemsResponsive(current,mode,opened,extensions,networkShares);
    if(!opened){ modalMessage(uiText("Folder unavailable").c_str(),{current,"",uiText("The device may be disconnected.")}); current.clear(); sel=0; continue; }
    const int n=(int)items.size(); if(n==0){ current.clear(); continue; }
    sel=std::max(0,std::min(sel,n-1));
    list.Reset();
    bool rebuild=false;
    while(!rebuild){
      if(!beginUiFrame()||railLeaving()) return {};
      SDL_Event event; navRepeat();
      while(!rebuild&&pollUiEvent(event)){
        const RowInput input=rowInput(event,list,n,sel,row);
        if(railLeaving()) return {};
        if(input.kind==RowInput::Back){
          if(current.empty()) return {};
          current=parentFolder(current); sel=0; rebuild=true;
        } else if(input.kind==RowInput::Button){
          if(input.value==BTN_X){ if(browserActions(items[sel],mode,list.RowRect(sel))) rebuild=true; }
          else if(input.value==BTN_Y&&mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()){ executePaste(current); rebuild=true; }
        } else if(input.kind==RowInput::Choose){
          const BrowserItem item=items[sel];
          if(item.kind==BrowserItemKind::Use) return item.path;
          if((mode==BrowserMode::SelectFile||mode==BrowserMode::SelectCard)&&item.kind==BrowserItemKind::File) return item.path;
          if(item.kind==BrowserItemKind::Paste){ executePaste(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Favorite){ toggleFavorite(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Up){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::ManageSmb){ networkSharesScreen(); sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::Directory){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::Location||item.kind==BrowserItemKind::Smb){
            if(ensurePathMounted(item.path)){ current=item.path; sel=0; rebuild=true; }
          }
        }
      }
      if(rebuild) break;
      g_page();
      // A both descends into folders and picks files, so it is "Select"; the
      // rest of the row depends on what this row and the clipboard can do.
      const BrowserItem &item=items[sel];
      std::vector<FootItem> hints;
      if(mode!=BrowserMode::Manage||item.kind!=BrowserItemKind::File) hints.push_back({"A","Select"});
      if(browserHasActions(item,mode)) hints.push_back({"X",mode==BrowserMode::Manage?"Actions":"Pin"});
      if(mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()) hints.push_back({"Y","Paste"});
      hints.push_back({"B","Back"});
      drawPageHints(hints);
      SDL_RenderPresent(g_ren); waitForNextFrame();
    }
  }
}

static std::string browseFolder(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectFolder,"Select game folder");
}

static std::string browseCoverImage(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectFile,"Select local cover",".png,.jpg,.jpeg,.webp,.bmp");
}

static void runFileManager() {
  runFileBrowser({},BrowserMode::Manage);
}

static bool isCpuBoostOption([[maybe_unused]] const Opt &option) {
#ifdef __SWITCH2__
  return option.key && strcmp(option.key,CPU_BOOST_KEY)==0;
#else
  return false;
#endif
}

static bool isBootElfOption(const Opt &option) {
  return option.key && strcmp(option.key,BOOT_ELF_KEY)==0;
}

static int choiceIdx(const Opt &o) {
  const char *cur = iniGet(o.key,o.def);
  if(o.ch==C_bool){
    if(strcmp(cur,"0")==0) return 0;
    if(strcmp(cur,"1")==0) return 1;
  }
  if(o.ch==C_offOn) return strcmp(cur,"0")==0?0:1;
  for (int i=0;i<o.nch;i++) if (!strcmp(o.ch[i].val, cur)) return i;
  return -1;
}
static bool isSwitchOption(const Opt &option) {
  if(option.type!=OT_CHOICE || option.nch!=2 || choiceIdx(option)<0) return false;
  const std::string_view first = option.ch[0].label;
  const std::string_view second = option.ch[1].label;
  return (first=="Off" && second=="On") || (first=="On" && second=="Off");
}

// Checked at most once a second: the settings screens ask every frame.
static bool lsfgDllInstalled() {
  static bool installed=false;
  static Uint32 checked=0;
  const Uint32 now=SDL_GetTicks();
  if(!checked||now-checked>=1000){
    installed=regularFileExists(LSFG_SHARED_DLL)||regularFileExists(LSFG_DLL);
    checked=now?now:1;
  }
  return installed;
}

// A status row's verdict: green when the console is set up as intended.
static bool statusRowOk([[maybe_unused]] const Opt &o) {
#ifndef __SWITCH2__
  if(isCpuCoresRow(o)) return allowedCpuCores()>=CPU_CORES_TOTAL;
#endif
  return lsfgDllInstalled();
}

static bool optEnabled(const Opt &o) {
  if(o.renderer&&strcmp(iniGet(RENDERER_KEY,"18"),o.renderer)!=0) return false;
  // Frame generation's own settings wait for the DLL.
  if(o.key&&o.gateKey&&!strcmp(o.gateKey,FRAMEGEN_KEY)&&!lsfgDllInstalled()) return false;
  if(!o.gateKey) return true;
  const char *value=iniGet(o.gateKey,o.gateOff);
  if(strcmp(o.gateOff,"false")==0&&strcmp(value,"0")==0) return false;
  if(strcmp(o.gateOff,"true")==0&&strcmp(value,"1")==0) return false;
  return strcmp(value,o.gateOff)!=0;
}

static double scaledOptionValue(const Opt &option)
{
  const char *text=iniGet(option.key,option.def);
  char *end=nullptr;
  double value=std::strtod(text,&end);
  if(end==text||*end!='\0'||!std::isfinite(value)) value=std::strtod(option.def,nullptr);
  return std::clamp(value*option.multiplier,static_cast<double>(option.lo),static_cast<double>(option.hi));
}

static void optValue(const Opt &o, char *out, int n) {
  out[0]=0;
  if (o.type==OT_CHOICE){ int i=choiceIdx(o); snprintf(out,n,"%s", i>=0?tr(o.ch[i].label):iniGet(o.key,o.def)); }
  else if (o.type==OT_RANGE) snprintf(out,n,"%s", iniGet(o.key,o.def));
  else if (o.type==OT_SCALED_RANGE) {
    const double value=std::round(scaledOptionValue(o)*100.0)/100.0;
    snprintf(out,n,"%g%s",value,o.suffix?o.suffix:"");
  }
  else if (o.type==OT_SUBMENU) snprintf(out,n,">");
  else if (o.type==OT_STATUS){
#ifndef __SWITCH2__
    if(isCpuCoresRow(o)) snprintf(out,n,"%d / %d",allowedCpuCores(),CPU_CORES_TOTAL);
    else
#endif
    snprintf(out,n,"%s",tr(lsfgDllInstalled()?"Installed":"Missing"));
  }
  else if (o.type==OT_TEXT || o.type==OT_FILE) {
    const char *value=iniGet(o.key,o.def);
    const std::string label=o.type==OT_FILE?fileNameOf(value):value;
    snprintf(out,n,"%s",label.empty()?tr(isBootElfOption(o)?"None":"Default"):label.c_str());
  }
}
static void optSetChoice(const Opt &o,const char *value) {
  // LSFG 2x needs the DLL first.
  if(o.key&&!strcmp(o.key,FRAMEGEN_KEY)&&!strcmp(value,"true")&&!lsfgDllInstalled()){
    iniSet(o.key,"false");
    modalMessage(uiText("LSFG is not ready").c_str(),{uiText("Lossless.dll was not found."),uiText("Copy it to:"),
                                                      LSFG_SHARED_DLL,uiText("then enable LSFG again.")});
    return;
  }
  iniSet(o.key,value);
  if(o.key && !strcmp(o.key,"Wrapper/Language")){
    const std::string previous(g_localization.Preference());
    if(!setLauncherLanguage(value)) iniSet(o.key,previous.c_str());
  }
}
static void optAdjust(const Opt &o, int dir) {
  if (!optEnabled(o)) return;
  if (o.type==OT_CHOICE){
    int i=choiceIdx(o);
    i=i<0?0:(i+dir+o.nch)%o.nch;
    optSetChoice(o,o.ch[i].val);
  }
  else if (o.type==OT_RANGE){
    const int v=std::clamp(static_cast<int>(std::lround(scaledOptionValue(o)))+dir*o.step,o.lo,o.hi);
    char value[24];
    snprintf(value,sizeof(value),"%d",v);
    iniSet(o.key,value);
  }
  else if (o.type==OT_SCALED_RANGE){
    const double v=std::clamp(scaledOptionValue(o)+dir*o.step,static_cast<double>(o.lo),static_cast<double>(o.hi));
    char b[24]; snprintf(b,sizeof(b),"%g",(double)v/o.multiplier); iniSet(o.key,b);
  }
}

// The questions a footer asks about the currently selected row, so that a hint
// appears only when its button really does something on this row.
static bool canResetOption(const Opt &option) {
  return option.key && option.type!=OT_SUBMENU && option.type!=OT_STATUS && optEnabled(option);
}
// What A does on this row, or nullptr when it does nothing at all.
static const char *confirmLabelForOption(const Opt &option) {
  if (option.type==OT_SUBMENU) return "Open";
  if (option.type==OT_STATUS || !optEnabled(option)) return nullptr;
  if (option.type==OT_TEXT) return "Edit";
  if (option.type==OT_FILE) return "Browse";
  return isSwitchOption(option)?"Change":"Select";
}
static std::vector<FootItem> optionHints(const Opt &option) {
  std::vector<FootItem> hints;
  if(const char *confirm=confirmLabelForOption(option)) hints.push_back({"A",confirm});
  hints.push_back({"X","Info"});
  if(canResetOption(option)) hints.push_back({"Y","Reset"});
  hints.push_back({"B","Back"});
  return hints;
}

static ui::Row optionRow(const Opt &o) {
  ui::Row row;
  row.label=tr(o.label);
  row.enabled=optEnabled(o);
  if(o.type==OT_SUBMENU){ row.kind=ui::Row::Opens; return row; }
  if(isSwitchOption(o)){
    row.kind=ui::Row::Toggle;
    row.on=!strcmp(o.ch[choiceIdx(o)].label,"On");
    return row;
  }
  char value[256]; optValue(o,value,sizeof(value));
  row.value=value;
  if(o.type==OT_TEXT||o.type==OT_FILE) row.kind=ui::Row::Opens;
  else if(o.type==OT_STATUS) row.valueColor=statusRowOk(o)?ui::GOOD:ui::WARNING;
  else row.kind=ui::Row::Stepped;
  return row;
}

static bool resetOption(const Opt &option)
{
  if (!canResetOption(option))
    return false;
  if (g_active==&g_global)
    storeSet(g_global,option.key,option.def);
  else
    storeRemove(*g_active,option.key); // Per-game Reset means inherit the global value.
  if (!strcmp(option.key,"Wrapper/Language"))
    setLauncherLanguage(storeGet(g_global,"Wrapper/Language","system"));
  return true;
}

// The game whose settings are open (empty for the global settings).
static std::string g_settingsGamePath;

// A text setting opens the keyboard; a file setting the file browser, from the folder of the current file (the BIOS
// and memory card folders for a bare file name, which the cores look up there; the game's folder for a boot ELF).
static void editOptionPath(const Opt &option)
{
  const std::string current=iniGet(option.key,option.def);
  if(option.type==OT_TEXT){
    char value[512]{};
    if(promptText(tr(option.label),current.c_str(),value,sizeof(value))) iniSet(option.key,value);
    return;
  }
  const bool card=std::string_view(option.key).starts_with("MemoryCards/");
  std::string start;
  if(current.find(":/")!=std::string::npos) start=parentFolder(current);
  else if(card) start=MEMCARDS_DIR;
  else if(std::string_view(option.key)=="Filenames/BIOS") start=BIOS_DIR;
  else if(isBootElfOption(option)&&!g_settingsGamePath.empty()) start=parentFolder(g_settingsGamePath);
  else start=DATA_DIR;
  const std::string selected=runFileBrowser(start,card?BrowserMode::SelectCard:BrowserMode::SelectFile,option.label,
                                            option.extension?option.extension:"",isBootElfOption(option));
  if(!selected.empty()) iniSet(option.key,selected.c_str());
}

static void showHelpCard(const char *section,const char *title,const char *kind,
                         const std::string &description,const char *current,
                         const char *scope) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800);
  std::string metadata=uiText(section&&*section?section:"Settings");
  for(const char *part:{kind,scope}) if(part&&*part&&uiText(part)!=metadata) metadata+="  -  "+uiText(part);
  const std::string heading=uiText(title&&*title?title:"Setting help");
  const auto lines=ui::Wrap(uiText(description.c_str()),width-inset*2,20);
  const int shown=std::min(10,(int)lines.size());
  const bool hasCurrent=current&&*current;
  const float height=118+shown*ui::LineHeight(20)+(hasCurrent?42:0)+20;
  for(;;){
    if(!beginUiFrame()) return;
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int touchX=0,touchY=0;
      if(touchFeed(event,&touchX,&touchY)==TOUCH_TAP) return;
      if(event.type==SDL_CONTROLLERBUTTONDOWN&&
         (event.cbutton.button==BTN_CONFIRM||
          event.cbutton.button==BTN_CANCEL||
          event.cbutton.button==BTN_X)) return;
    }
    g_page();
    const SDL_FRect box=ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},heading,25,ui::INK,-1,true,true);
    ui::Line({box.x+inset,box.y+62,width-inset*2,26},metadata,17,ui::BLUE,-1,true);
    for(int line=0;line<shown;line++)
      ui::Line({box.x+inset,box.y+102+line*ui::LineHeight(20),width-inset*2,ui::LineHeight(20)},lines[line],20,ui::SOFT);
    if(hasCurrent)
      ui::Line({box.x+inset,box.y+height-56,width-inset*2,30},uiText("Current: ")+current,20,ui::INK,-1,true);
    drawFooterHints({{"B","Back"}});
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
}

static void showOptionHelp(const char *section,const Opt &option,
                           const char *scope) {
  SettingHelpInfo help=settingHelpFor(option);
  char value[256]={};
  const char *current=nullptr;
  if(option.type!=OT_SUBMENU){
    optValue(option,value,sizeof(value));
    current=value;
  }
  showHelpCard(section,option.label,help.kind,help.text,current,scope);
}

static const char *settingsScreenDescription(int screen) {
  switch(screen){
    case SCR_GRAPHICS:
      return "Selects the renderer and the resolution scale, and configures display, rendering, post-processing, textures, and the on-screen display.";
    case SCR_DISPLAY:
      return "Sets the image's shape, widescreen and no-interlace patches, deinterlacing, filtering, and cropping.";
    case SCR_OSD:
      return "Chooses the performance counters and messages shown during play.";
    case SCR_ENHANCE:
      return "Controls filtering, dithering, blending and GS accuracy, with the advanced graphics settings and the manual hardware fixes.";
    case SCR_POST:
      return "Applies sharpening, anti-aliasing, color adjustment and TV shaders to the final image.";
    case SCR_TEXTURES:
      return "Controls texture preloading and upscaling, and custom replacement textures.";
    case SCR_GS_ADVANCED:
      return "GS multithreading, GPU readback and pipeline controls. Keep the defaults unless a game needs a change.";
    case SCR_GS_FIXES:
      return "Manual hardware fixes for games with rendering problems. Automatic fixes from the game database still apply.";
    case SCR_AUDIO:
      return "Controls volume, synchronization, and buffering. Smaller buffers reduce audio delay but are less tolerant of uneven performance.";
    case SCR_EMU:
#ifdef __SWITCH2__
      return "CPU Boost, CPU emulation, speed, manual game fixes, game patches and cheats. In game, L + R + Plus opens the quick menu.";
#else
      return "The allowed CPU cores, CPU emulation, speed, manual game fixes, game patches and cheats. In game, L + R + Plus opens the quick menu.";
#endif
    case SCR_CPU:
      return "EE and VU speed settings, threading, and automatic performance tuning.";
    case SCR_ADVANCED:
      return "EE, VU and IOP rounding, clamping and recompilers. Defaults are strongly recommended unless a game needs a documented override.";
    case SCR_GAMEFIXES:
      return "Automatic compatibility fixes, and manual workarounds for individual games.";
    case SCR_FRAMERATE:
      return "VSync and frame pacing, normal, fast-forward and slow-motion speeds, and the base NTSC and PAL rates.";
    case SCR_CONTROLLER:
      return "Switch controllers fill connected PS2 slots in order (1A, 2A, 1B through 1D, then 2B through 2D).";
    case SCR_PAD1:
    case SCR_PAD2:
    case SCR_PAD3:
    case SCR_PAD4:
    case SCR_PAD5:
    case SCR_PAD6:
    case SCR_PAD7:
    case SCR_PAD8:
      return "Stick, pressure and vibration settings, then the Switch button each PS2 button is read from.";
    case SCR_HOTKEYS:
      return "The first local controller toggles fast-forward. After a shortcut, release all its buttons before using them again.";
    case SCR_SYSTEM:
      return "Memory cards, save state backups and autosaves, the BIOS and boot, and network and hard disk emulation.";
    case SCR_BOOT:
      return "Chooses the BIOS (the first one in the bios folder when none is set) and how the PS2 boots, with a game's own boot ELF and the host filesystem for mods.";
    case SCR_NETWORK:
      return "Emulates the PS2 network adapter and hard disk drive, for online and HDD-capable games.";
    case SCR_RA_ADVANCED:
      return "Notifications, overlays, sounds and special modes of RetroAchievements.";
    case SCR_FRAMEGEN:
#ifdef __SWITCH2__
      return "Configures LSFG 2x frame generation for Vulkan and Drako3D. It creates intermediate display frames but does not make PS2 emulation run faster. Each game starts with it off: turn it on from the quick menu (L + R + Plus).";
#else
      return "Configures LSFG 2x frame generation for Vulkan and Deko3D. It creates intermediate display frames but does not make PS2 emulation run faster. Each game starts with it off: turn it on from the quick menu (L + R + Plus).";
#endif
    default:
      return "Opens this group of emulator settings.";
  }
}

// A list that drops down from a row.
static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,bool localizeChoices) {
  constexpr float itemHeight=44,padding=10,textInset=18,markSpace=34;
  constexpr int textSize=20,maxVisible=8;
  const auto label=[&](int index){ return localizeChoices?tr(labels[index]):labels[index]; };
  float widest=0;
  for(int index=0;index<count;++index) widest=std::max(widest,ui::TextWidth(label(index),textSize));
  SDL_FRect box{};
  box.w=std::ceil(std::clamp(widest+(textInset+padding)*2+markSpace,240.f,row.w*.75f));
  box.x=row.x+row.w-box.w;
  const float bottom=SH-ui::FOOTER_HEIGHT-12,spaceBelow=bottom-(row.y+row.h),spaceAbove=row.y-16;
  const float wanted=std::min(count,maxVisible)*itemHeight+padding*2;
  const bool below=spaceBelow>=wanted||spaceBelow>=spaceAbove;
  const int visible=std::clamp((int)(((below?spaceBelow:spaceAbove)-padding*2)/itemHeight),1,std::min(count,maxVisible));
  box.h=visible*itemHeight+padding*2;
  box.y=below?row.y+row.h+4:row.y-box.h-4;
  int selection=std::clamp(current,0,count-1);
  int top=std::clamp(selection-visible/2,0,std::max(0,count-visible));
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int x=0,y=0;
      const TouchKind touch=touchFeed(event,&x,&y);
      if(touchScrollList(touch,selection,top,count,visible)) continue;
      if(touch==TOUCH_TAP){
        const SDL_FRect list{box.x,box.y+padding,box.w,visible*itemHeight};
        return ui::Contains(list,(float)x,(float)y)?top+(int)((y-list.y)/itemHeight):-1;
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        switch(event.cbutton.button){
          case SDL_CONTROLLER_BUTTON_DPAD_UP: selection=(selection+count-1)%count; break;
          case SDL_CONTROLLER_BUTTON_DPAD_DOWN: selection=(selection+1)%count; break;
          case BTN_CONFIRM: return selection;
          case BTN_CANCEL: return -1;
        }
      }
      if(selection<top) top=selection;
      if(selection>=top+visible) top=selection-visible+1;
    }
    g_page();
    fillRect(0,0,SW,SH,{0,0,0,100});
    ui::Shadow(box,20);
    ui::Round(box,20,ui::POPUP);
    for(int index=top;index<top+visible;++index){
      const SDL_FRect item{box.x+padding,box.y+padding+(index-top)*itemHeight,box.w-padding*2,itemHeight};
      const bool selected=index==selection;
      if(selected) ui::Round(item,12,ui::INK);
      ui::Line({item.x+textInset,item.y,item.w-textInset*2-markSpace,item.h},label(index),textSize,selected?ui::ON_INK:ui::INK,-1,selected);
      if(index==current) ui::Symbol(ui::Icon::Check,item.x+item.w-26,item.y+item.h/2,26,selected?ui::ON_INK:ui::ACCENT);
    }
    if(count>visible){
      const float track=visible*itemHeight,thumb=std::max(24.f,track*visible/count);
      ui::Round({box.x+box.w-7,box.y+padding+(track-thumb)*top/(count-visible),4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
  return -1;
}
static void optChoosePopup(const Opt &o,const SDL_FRect &row) {
  if(o.type!=OT_CHOICE || o.nch<=0) return;
  std::vector<const char*> labels;
  labels.reserve(o.nch);
  for(int i=0;i<o.nch;++i) labels.push_back(o.ch[i].label);
  const int idx=dropdown(row,labels.data(),o.nch,choiceIdx(o),true);
  if(idx>=0)
    optSetChoice(o,o.ch[idx].val);
}

// A slider for an option with a range of values. Between its steps it can have a value of its own, like 59.94 Hz.
static void optRangePopup(const Opt &o) {
  const auto shown=[&](double value){
    char text[32]; snprintf(text,sizeof(text),"%g%s",std::round(value*100)/100,o.suffix?o.suffix:"");
    return std::string(text);
  };
  const double initial=scaledOptionValue(o),lowest=o.lo,highest=o.hi;
  double value=initial;
  const int large=std::max(o.step,(o.hi-o.lo)/20/o.step*o.step);
  constexpr float height=300,inset=40;
  const float width=ui::PopupWidth(800);
  const SDL_FRect box=ui::PopupRect(width,height);
  const float trackX=box.x+inset,trackW=width-inset*2,trackY=box.y+148,buttonW=(trackW-12)/2;
  const SDL_FRect cancel{trackX,box.y+height-82,buttonW,56},apply{trackX+buttonW+12,cancel.y,buttonW,56};
  const auto at=[&](float x){
    const float part=std::clamp((x-trackX)/trackW,0.f,1.f)*(o.hi-o.lo);
    return (double)std::clamp(o.lo+(int)std::lround(part/o.step)*o.step,o.lo,o.hi);
  };
  const auto save=[&]{
    if(value==initial) return;
    char text[24]; snprintf(text,sizeof(text),"%g",value/o.multiplier); iniSet(o.key,text);
  };
  bool dragging=false;
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      if(event.type==SDL_FINGERDOWN||event.type==SDL_FINGERMOTION||event.type==SDL_FINGERUP){
        const float x=event.tfinger.x*SW,y=event.tfinger.y*SH;
        if(event.type==SDL_FINGERDOWN) dragging=x>=trackX-30&&x<=trackX+trackW+30&&std::fabs(y-trackY)<=36;
        if(dragging) value=at(x);
        const bool released=event.type==SDL_FINGERUP;
        if(released&&!dragging&&ui::Contains(apply,x,y)){ save(); touchFeed(event,nullptr,nullptr); return; }
        if(released&&!dragging&&ui::Contains(cancel,x,y)){ touchFeed(event,nullptr,nullptr); return; }
        if(released) dragging=false;
        touchFeed(event,nullptr,nullptr);
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: value-=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: value+=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: value-=large; break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: value+=large; break;
        case BTN_Y: value=std::strtod(o.def,nullptr)*o.multiplier; break;
        case BTN_CONFIRM: save(); return;
        case BTN_CANCEL: return;
      }
      value=std::clamp(value,lowest,highest);
    }
    g_page();
    ui::Popup(width,height);
    const std::string current=shown(value);
    const float valueWidth=std::min(ui::TextWidth(current,30)+2,trackW/2);
    ui::Line({trackX,box.y+26,trackW-valueWidth-20,44},tr(o.label),25,ui::INK,-1,true,true);
    ui::Line({trackX+trackW-valueWidth,box.y+26,valueWidth,44},current,30,ui::ACCENT,1);
    ui::Line({trackX,trackY-56,trackW,28},shown(o.lo),17,ui::SOFT);
    ui::Line({trackX,trackY-56,trackW,28},shown(o.hi),17,ui::SOFT,1);
    const float position=(float)((value-lowest)/std::max(1,o.hi-o.lo));
    ui::Progress({trackX,trackY-5,trackW,10},position);
    ui::Round({trackX+position*trackW-15,trackY-15,30,30},15,ui::INK);
    ui::Button(cancel,tr("Cancel"),false);
    ui::Button(apply,tr("Apply"),true);
    drawFooterHints({{"A","Apply"},{"Y","Reset"},{"B","Cancel"}});
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
}

// What A does to an option.
static void optActivate(const Opt &o,const SDL_FRect &row) {
  if(!optEnabled(o)) return;
  if(o.type==OT_CHOICE&&o.nch>2) optChoosePopup(o,row);
  else if(o.type==OT_RANGE||o.type==OT_SCALED_RANGE) optRangePopup(o);
  else if(o.type==OT_TEXT||o.type==OT_FILE) editOptionPath(o);
  else optAdjust(o,1);
}

static int s_setSel[2][SCR_COUNT]{};
static bool optVisible(const Opt &o) {
  if(o.type==OT_SUBMENU){
    if(const char *key=MultitapKeyForControllerScreen(o.sub)){
      const char *value=iniGet(key,"false");
      return !strcmp(value,"true")||!strcmp(value,"1");
    }
  }
  if(!o.key) return true;
  const bool fixedMode=strcmp(iniGet(FRAMEGEN_MODE_KEY,"adaptive"),"fixed")==0;
  if(!strcmp(o.key,FRAMEGEN_MULTIPLIER_KEY)) return fixedMode;
  if(!strcmp(o.key,FRAMEGEN_TARGET_FPS_KEY)) return !fixedMode;
  return true;
}

static void runSettings(int scr, const char *ctx) {
  Screen base=launcherScreen(scr);
  // CPU Boost is global only.
  if(g_active!=&g_global && isCpuBoostOption(base.opts[0])){
    ++base.opts;
    --base.n;
  }
  const bool hideBootElf=(g_active==&g_global && std::any_of(base.opts,base.opts+base.n,isBootElfOption));
  std::vector<Opt> rows;
  Screen S=base;
  auto rebuildRows=[&]{
    rows.clear();
    rows.reserve(base.n);
    for(int i=0;i<base.n;++i){
      const Opt &o=base.opts[i];
      if(hideBootElf && isBootElfOption(o)) continue;
      if(!optVisible(o)) continue;
      rows.push_back(o);
    }
    S.opts=rows.data();
    S.n=(int)rows.size();
  };
  rebuildRows();
  int &sel=s_setSel[g_active==&g_global?0:1][scr];
  if(sel<0||sel>=S.n) sel=0;
  while(sel<S.n-1 && !optEnabled(S.opts[sel])) sel++;
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){ return optionRow(S.opts[index]); };
  const PageScope page([&]{
    list.Layout(drawPageFrame(tr(S.title),ctx?ctx:""),S.n,{},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    rebuildRows();
    if(sel<0||sel>=S.n) sel=std::max(0,S.n-1);
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      const RowInput input=rowInput(e,list,S.n,sel,row);
      if(input.kind==RowInput::Back) return;
      const Opt &o=S.opts[sel];
      if(input.kind==RowInput::Step){
        optAdjust(o,input.value);
        rebuildRows();
        if(sel>=S.n) sel=std::max(0,S.n-1);
      }
      else if(input.kind==RowInput::Choose){
        if(o.type==OT_SUBMENU) runSettings(o.sub,ctx);
        else optActivate(o,list.RowRect(sel));
        if(railLeaving()) return;
        rebuildRows();
        if(sel>=S.n) sel=std::max(0,S.n-1);
      }
      else if(input.kind==RowInput::Button&&input.value==BTN_X)
        showOptionHelp(tr(S.title),o,ctx&&*ctx?tr("Per-game setting"):tr("Global setting"));
      else if(input.kind==RowInput::Button&&input.value==BTN_Y&&resetOption(o)){
        toast(tr("Setting reset to default"));
        rebuildRows();
        if(sel>=S.n) sel=std::max(0,S.n-1);
      }
    }
    g_page();
    drawPageHints(optionHints(S.opts[sel]));
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
}
static std::string launcherUpdateStatusText() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  switch(snapshot.state){
    case LauncherUpdateState::Checking: return "Checking...";
    case LauncherUpdateState::UpdateAvailable: return snapshot.release.tag+" available";
    case LauncherUpdateState::UpToDate: return "Up to date";
    case LauncherUpdateState::Downloading: {
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const uint64_t percent=total?std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      return "Downloading "+std::to_string(percent)+"%";
    }
    case LauncherUpdateState::ReadyToInstall: return "Ready to install";
    case LauncherUpdateState::Installing: return "Installing...";
    case LauncherUpdateState::Installed: return "Ready to exit";
    case LauncherUpdateState::Cancelled: return "Cancelled";
    case LauncherUpdateState::Error: return "Check failed";
    case LauncherUpdateState::Idle: break;
  }
  return std::string("Installed ")+installedReleaseTag();
}

// A tap on the Check for updates button arrives as this made-up controller button.
static constexpr int UPDATE_BUTTON_TAP=SDL_CONTROLLER_BUTTON_MAX;

static void launcherSettingsScreen() {
  static int sel=0;
  const int optionCount=(int)(sizeof(S_launcher)/sizeof(Opt));
  // Check for updates is a button below the rows.
  const int keyRow=optionCount,updateRow=optionCount+1,count=optionCount+2;
  auto applyChange=[&](){
    setLauncherLanguage(storeGet(g_global,"Wrapper/Language","system"));
    applyLauncherAppearance();
    uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
  };
  auto finish=[&](){ storeSave(g_global,LAUNCHER_INI); };
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){
    if(index<optionCount) return optionRow(S_launcher[index]);
    ui::Row item; item.kind=ui::Row::Opens;
    item.label=tr("SteamGridDB API key");
    item.value=tr(storeGet(g_global,"Wrapper/SteamGridDBKey","")[0]?"Configured":"Not configured");
    return item;
  };
  SDL_FRect button{};
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(tr("Launcher"));
    constexpr float buttonHeight=58,statusHeight=34;
    list.Layout({panel.x,panel.y,panel.w,panel.h-buttonHeight-statusHeight-20},keyRow+1);
    drawRows(list,sel,row);
    const SDL_FRect &rows=list.PanelRect();
    const float width=std::min(500.f,panel.w-40);
    button={panel.x+(panel.w-width)/2,rows.y+rows.h+20,width,buttonHeight};
    const bool selected=sel==updateRow&&!(g_rail&&g_rail->focused);
    ui::Round(button,14,ui::TILE);
    ui::Button(button,tr("Check for updates"),selected);
    ui::Line({panel.x,button.y+buttonHeight+6,panel.w,statusHeight-6},launcherUpdateStatusText(),17,selected?ui::INK:ui::SOFT,0);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()){ finish(); return; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ finish(); return; }
      const bool onOption=sel<optionCount;
      if(input.kind==RowInput::Button&&input.value==UPDATE_BUTTON_TAP){
        sel=updateRow;
        uiAudioPlay(UiSound::Confirm);
        runUpdateScreen();
      }
      else if(input.kind==RowInput::Step&&onOption){ optAdjust(S_launcher[sel],input.value); applyChange(); }
      else if(input.kind==RowInput::Choose){
        if(sel==updateRow) runUpdateScreen();
        else if(sel==keyRow){
          char key[128];
          const std::string current=storeGet(g_global,"Wrapper/SteamGridDBKey","");
          if(promptTextMode(tr("SteamGridDB API key"),current.c_str(),key,sizeof(key),true,true)){
            storeSet(g_global,"Wrapper/SteamGridDBKey",trim(key).c_str());
            storeSave(g_global,LAUNCHER_INI);
          }
        }
        else { optActivate(S_launcher[sel],list.RowRect(sel)); applyChange(); }
      } else if(input.kind==RowInput::Button&&input.value==BTN_X){
        if(onOption) showOptionHelp("Launcher",S_launcher[sel],"Launcher setting");
        else if(sel==keyRow) showHelpCard("Launcher","SteamGridDB API key","Online account",
          "Stores the API key used to search and download game covers, Classic backgrounds and shortcut icons. Select this row again to replace an incorrect key.",nullptr,"Launcher setting");
        else showHelpCard("Launcher","Check for updates","Verified launcher update",
                          "Checks the latest published ARMSX2-nx GitHub release, verifies its SHA-256 digest and NRO structure, then safely replaces this launcher with rollback recovery.",
                          nullptr,"Launcher action");
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y&&onOption&&resetOption(S_launcher[sel])){
        applyChange();
        toast(tr("Setting reset to default"));
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y&&sel==keyRow){
        storeRemove(g_global,"Wrapper/SteamGridDBKey");storeSave(g_global,LAUNCHER_INI);
        toast(tr("Setting reset to default"));
      }
    }
    g_page();
    if(sel<optionCount) drawPageHints(optionHints(S_launcher[sel]));
    else if(sel==keyRow&&storeGet(g_global,"Wrapper/SteamGridDBKey","")[0])
      drawPageHints({{"A","Open"},{"X","Info"},{"Y","Reset"},{"B","Back"}});
    else drawPageHints({{"A","Open"},{"X","Info"},{"B","Back"}});
    g_footHits.push_back({button,UPDATE_BUTTON_TAP});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static void gameSourcesScreen() {
  int sel=0;
  const SettingsPage open;
  auto sources=loadGameSources();
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=uiText("Add game folder"); item.icon=ui::Icon::Plus; }
    else { item.label=sources[index-1]; item.icon=ui::Icon::Folder; item.kind=ui::Row::Opens; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Game folders")),1+(int)sources.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)sources.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(sources.size()>=16){ toastStatic("Maximum of 16 game folders"); continue; }
        std::string selected=browseFolder({});
        if(!selected.empty()){
          std::string identity=pathIdentity(selected);
          if(std::any_of(sources.begin(),sources.end(),[&](const std::string &path){ return pathIdentity(path)==identity; })){
            toastStatic("Folder already added");
          } else {
            ensureSavedPathMountedAtStartup(selected); sources.push_back(selected); saveGameSources(sources); g_rescanAfterSettings=true; sel=(int)sources.size();
          }
          rebuild=true;
        }
      } else {
        const char *actions[]={"Change folder","Move up","Move down","Remove"};
        const int action=dropdown(list.RowRect(sel),actions,4,-1,true); const size_t index=(size_t)(sel-1);
        if(action==0){
          std::string selected=browseFolder(sources[index]);
          if(!selected.empty()){
            std::string identity=pathIdentity(selected); bool duplicate=false;
            for(size_t i=0;i<sources.size();i++) if(i!=index&&pathIdentity(sources[i])==identity) duplicate=true;
            if(duplicate){ toastStatic("Folder already added"); }
            else { ensureSavedPathMountedAtStartup(selected); sources[index]=selected; saveGameSources(sources); g_rescanAfterSettings=true; }
            rebuild=true;
          }
        } else if(action==1&&index>0){ std::swap(sources[index],sources[index-1]); saveGameSources(sources); sel--; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==2&&index+1<sources.size()){ std::swap(sources[index],sources[index+1]); saveGameSources(sources); sel++; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==3&&confirmBox(uiText("Remove game folder?").c_str(),{sources[index],"",uiText("No files will be deleted.")},"Remove")){
          sources.erase(sources.begin()+index); saveGameSources(sources); sel=std::max(0,sel-1); g_rescanAfterSettings=true; rebuild=true;
        }
      }
    }
    if(rebuild){ sources=loadGameSources(); sel=std::clamp(sel,0,(int)sources.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static void libraryStorageScreen() {
  static int sel=0;
  constexpr int rowCount=4;
#ifdef __SWITCH2__
  constexpr const char *fileLocations="SD / SMB";
#else
  constexpr const char *fileLocations="SD / USB / SMB";
#endif
  const SettingsPage open;
  const auto row=[&](int index){
    static const char *labels[rowCount]={"Game folders","File manager","SMB network shares","Download covers"};
    static const ui::Icon icons[rowCount]={ui::Icon::Folder,ui::Icon::File,ui::Icon::Network,ui::Icon::Download};
    ui::Row item;
    item.label=tr(labels[index]); item.icon=icons[index]; item.kind=ui::Row::Opens;
    if(index==0){
      const size_t folders=loadGameSources().size();
      item.value=std::to_string(folders)+" "+uiText(folders==1?"folder":"folders");
    } else if(index==1) item.value=tr(fileLocations);
    else if(index==2){
      const auto shares=loadSmbSharesFromStore();
      const auto mounted=std::count_if(shares.begin(),shares.end(),[](const auto &share){ return SwitchStorage::IsSmbMounted(share.id); });
      item.value=std::to_string(mounted)+" / "+std::to_string(shares.size());
    } else item.value="SteamGridDB";
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Library & storage")),rowCount,{},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,rowCount,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose){
        if(sel==0) gameSourcesScreen();
        else if(sel==1) runFileManager();
        else if(sel==2) networkSharesScreen();
        else downloadAllCovers();
        if(railLeaving()) return;
      } else if(input.kind==RowInput::Button&&input.value==BTN_X&&sel==3)
        showHelpCard("Library & storage","Download covers","Library artwork",
                     "Downloads missing covers and Classic backgrounds from SteamGridDB. Existing local artwork is kept.",
                     nullptr,"Launcher action");
    }
    g_page();
    if(sel==3) drawPageHints({{"A","Select"},{"X","Info"},{"B","Back"}});
    else drawPageHints({{"A","Open"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static bool retroAchievementsLoggedIn() {
  return storeGet(g_global,"Achievements/Username","")[0]&&
         storeGet(g_global,"Achievements/Token","")[0];
}

static bool retroAchievementsSignIn() {
  if(!g_griddbReady){
    modalMessageStatic("RetroAchievements",{"The network service is unavailable.","Check the Switch internet connection and try again."});
    return false;
  }

  const std::string initialUsername=storeGet(g_global,"Achievements/Username","");
  char usernameBuffer[96]{};
  snprintf(usernameBuffer,sizeof(usernameBuffer),"%s",
           initialUsername.c_str());
  if(!promptTextMode("RetroAchievements username",initialUsername.c_str(),
                     usernameBuffer,sizeof(usernameBuffer),false,false,
                     "Sign in to enable achievements.","Username"))
    return false;
  const std::string username=trim(usernameBuffer);
  if(username.empty()||username.find_first_of("\r\n")!=std::string::npos){
    modalMessageStatic("RetroAchievements",{"Enter a valid username."});
    return false;
  }

  char password[192]{};
  if(!promptTextMode("RetroAchievements password","",password,sizeof(password),
                     true,false,"","Password")){
    retroAchievementsClearSecret(password,sizeof(password));
    return false;
  }

  toastStatic("Signing in to RetroAchievements...");
  g_page();
  SDL_RenderPresent(g_ren);
  RetroAchievementsLoginResponse response;
  const RetroAchievementsLoginResult result=
      retroAchievementsLoginWithPassword(username,password,response);
  retroAchievementsClearSecret(password,sizeof(password));
  if(result!=RetroAchievementsLoginResult::Success){
    modalMessage(uiText("RetroAchievements sign-in failed").c_str(),{
      response.error.empty()?"The account could not be signed in.":response.error
    });
    return false;
  }
  if(response.username.find_first_of("\r\n")!=std::string::npos||
     response.token.find_first_of("\r\n")!=std::string::npos||
     response.token.size()>=256){
    modalMessageStatic("RetroAchievements",{"The server returned an invalid account token."});
    return false;
  }

  storeSet(g_global,"Achievements/Username",response.username.c_str());
  storeSet(g_global,"Achievements/Token",response.token.c_str());
  storeSet(g_global,"Achievements/Enabled","true");
  normalizeRetroAchievementsStore(g_global);
  if(!storeSave(g_global,LAUNCHER_INI)){
    modalMessageStatic("RetroAchievements",{"Signed in, but launcher.ini could not be saved."});
    return false;
  }
  syncRetroAchievementsToEmulatorConfig();
  modalMessage(uiText("RetroAchievements").c_str(),{uiText("Signed in as ")+response.username+".",
               uiText("Achievements will activate the next time a game starts.")});
  return true;
}

static void retroAchievementsScreen() {
  enum { RA_ENABLED,RA_HARDCORE,RA_NOTIFICATIONS,RA_OPTIONS,RA_SIGN_IN,RA_SIGN_OUT,RA_ROW_COUNT };
  static const char *keys[]={"Achievements/Enabled","Achievements/ChallengeMode","Achievements/Notifications"};
  static const char *defaults[]={"false","false","true"};
  static int sel=0;
  const SettingsPage open;
  auto isOn=[&](int index){ return !strcmp(storeGet(g_global,keys[index],defaults[index]),"true"); };
  auto save=[&]{
    normalizeRetroAchievementsStore(g_global);
    storeSave(g_global,LAUNCHER_INI);
    syncRetroAchievementsToEmulatorConfig();
  };
  auto activate=[&]{
    if(sel==RA_SIGN_IN||(sel==RA_ENABLED&&!retroAchievementsLoggedIn())) retroAchievementsSignIn();
    else if(sel<=RA_NOTIFICATIONS){ storeSet(g_global,keys[sel],isOn(sel)?"false":"true"); save(); }
    else if(sel==RA_OPTIONS){ runSettings(SCR_RA_ADVANCED,nullptr); save(); }
    else if(confirmBoxStatic("Sign out of RetroAchievements?",{
              "The saved account token will be removed.","Achievements will be disabled."},"Sign out")){
      storeSet(g_global,"Achievements/Enabled","false");
      storeSet(g_global,"Achievements/Username","");
      storeSet(g_global,"Achievements/Token","");
      save();
      // The core keeps the token in its secrets file, which holds nothing else.
      remove((std::string(INIS_DIR)+"/secrets.ini").c_str());
    }
  };
  const auto row=[&](int index){
    static const char *labels[]={"Achievements","Hardcore mode","Notifications","Achievement options","Sign in","Sign out"};
    const bool loggedIn=retroAchievementsLoggedIn();
    ui::Row item;
    item.label=tr(index==RA_SIGN_IN&&loggedIn?"Change account":labels[index]);
    if(index<=RA_NOTIFICATIONS){ item.kind=ui::Row::Toggle; item.on=isOn(index)&&(index!=RA_ENABLED||loggedIn); }
    else if(index==RA_OPTIONS) item.kind=ui::Row::Opens;
    else if(index==RA_SIGN_IN){ item.kind=ui::Row::Opens; item.value=loggedIn?storeGet(g_global,"Achievements/Username",""):tr("Not signed in"); }
    else item.enabled=loggedIn;
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame("RetroAchievements"),RA_ROW_COUNT,{{0,""},{RA_SIGN_IN,tr("Account")}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,RA_ROW_COUNT,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose) activate();
      if(railLeaving()) return;
    }
    if(!row(sel).enabled) sel=RA_SIGN_IN;
    g_page();
    drawPageHints({{"A",sel<=RA_NOTIFICATIONS?"Change":sel==RA_OPTIONS?"Open":"Select"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static void runSettingsRoot(const char *ctx) {
  struct Page { ui::Icon icon; const char *label; int screen; std::function<void()> open; };
  const bool global=!(ctx&&*ctx);
  std::vector<Page> pages;
  const auto add=[&](ui::Icon icon,int screen){
    pages.push_back({icon,g_screens[screen].title,screen,[=]{ runSettings(screen,ctx); }});
  };
  if(global){
    pages.push_back({ui::Icon::Brush,"Launcher",-1,launcherSettingsScreen});
    pages.push_back({ui::Icon::Folder,"Library & storage",-1,libraryStorageScreen});
    pages.push_back({ui::Icon::Cup,"RetroAchievements",-1,retroAchievementsScreen});
  }
  add(ui::Icon::Frames,SCR_FRAMEGEN);
  add(ui::Icon::System,SCR_EMU);
  add(ui::Icon::Display,SCR_GRAPHICS);
  add(ui::Icon::Sound,SCR_AUDIO);
  add(ui::Icon::Pad,SCR_CONTROLLER);
  add(ui::Icon::Save,SCR_SYSTEM);
  static int savedSelection[2]={};
  int &saved=savedSelection[global?0:1];
  Rail rail;
  for(const Page &page:pages) rail.categories.push_back({page.icon,page.label});
  rail.detail=global?"Global settings":ctx;
  rail.selected=std::clamp(saved,0,(int)pages.size()-1);
  rail.info=[&](int index){
    const Page &page=pages[index];
    const std::string_view label=page.label;
    if(page.screen>=0)
      showHelpCard(global?"Settings":"Game settings",page.label,"Settings category",settingsScreenDescription(page.screen),nullptr,
                   global?"Global settings":"Per-game overrides");
    else if(label=="Launcher")
      showHelpCard("Settings",page.label,"Launcher appearance",
                   "Changes the launcher's theme, library grid, labels, animations, sounds, and update checks.",
                   nullptr,"Settings category");
    else if(label=="Library & storage")
      showHelpCard("Settings",page.label,"Game and file management",
                   "Manages the scanned game folders, files, SMB network shares, and cover downloads.",
                   nullptr,"Settings category");
    else
      showHelpCard("Settings",page.label,"Online achievements",
                   "Signs in to RetroAchievements and controls achievements, hardcore mode, and unlock notifications. Account credentials are stored as a reusable token after sign-in.",
                   nullptr,"Settings category");
  };
  beginScreenFx();
  g_rail=&rail;
  while(!g_exitRequested){
    rail.jump=-1;
    pages[rail.selected].open();
    if(rail.jump<0||rail.left) break;
    rail.selected=rail.jump;
  }
  saved=rail.selected;
  g_rail=nullptr;
  beginScreenFx();
}

static void toast(const char *msg) {
  g_toastMessage=msg?msg:"";
  g_toastUntil=SDL_GetTicks()+1800;
  SDL_Event wake{};wake.type=SDL_USEREVENT;wake.user.code=0x544f4153; // TOAS
  SDL_PushEvent(&wake);
}

static std::string uiText(const char *text){
  return std::string(g_localization.Translate(text?text:""));
}

static void toastStatic(const char *msg){
  const std::string translated=uiText(msg);
  toast(translated.c_str());
}

static void drawPopupPage(){
  if(g_page) g_page();
  else { clearUiBackground(); fillRect(0,0,SW,SH,{6,11,21,110}); }
}

// Lines are joined, with an empty one for a gap.
static std::string joinLines(const std::vector<std::string> &lines){
  std::string text;
  for(const std::string &line:lines) text+=(text.empty()?"":"\n")+line;
  while(!text.empty()&&text.back()=='\n') text.pop_back();
  return text;
}

static void modalMessage(const char *title, const std::vector<std::string> &lines) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800);
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int visible=std::min(12,(int)text.size()),last=(int)text.size()-visible;
  const float lineHeight=ui::LineHeight(20)+2;
  int top=0;
  for (;;) {
    if(!beginUiFrame()) return;
    SDL_Event e;
    navRepeat();
    while (pollUiEvent(e)) {
      pumpStick(e);
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(e,&tx,&ty);
      if(touch==TOUCH_TAP) return;
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN) top+=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
      if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        if(e.cbutton.button == BTN_CONFIRM || e.cbutton.button == BTN_CANCEL) return;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) top++;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) top--;
      }
      top=std::clamp(top,0,last);
    }
    drawPopupPage();
    const SDL_FRect box=ui::Popup(width,92+visible*lineHeight+20);
    ui::Line({box.x+inset,box.y+22,box.w-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<visible;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,box.w-inset*2,lineHeight},text[top+line],20,ui::SOFT);
    if(last){
      const float track=visible*lineHeight,thumb=std::max(24.f,track*visible/text.size());
      ui::Round({box.x+box.w-14,box.y+80+(track-thumb)*top/last,4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Continue"}});
    SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static void modalMessageStatic(const char *title,std::initializer_list<const char*> lines){
  std::vector<std::string> translated;
  translated.reserve(lines.size());
  for(const char *line:lines)translated.emplace_back(uiText(line));
  const std::string shown=uiText(title);
  modalMessage(shown.c_str(),translated);
}

static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger) {
  constexpr float inset=26,buttonHeight=56;
  const float width=ui::PopupWidth(620),buttonWidth=(width-inset*2-12)/2;
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int count=std::min(9,(int)text.size());
  const float lineHeight=ui::LineHeight(20)+2,height=92+count*lineHeight+18+buttonHeight+inset;
  const SDL_FRect box=ui::PopupRect(width,height);
  const SDL_FRect no{box.x+inset,box.y+height-buttonHeight-inset,buttonWidth,buttonHeight};
  const SDL_FRect yes{no.x+buttonWidth+12,no.y,buttonWidth,buttonHeight};
  bool choice=danger==nullptr;
  for(;;){
    if(!beginUiFrame()) return false;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ui::Contains(yes,(float)tx,(float)ty)) return true;
        if(ui::Contains(no,(float)tx,(float)ty)) return false;
      }
      if(e.type==SDL_CONTROLLERBUTTONDOWN){
        if(e.cbutton.button==BTN_CONFIRM) return choice;
        if(e.cbutton.button==BTN_CANCEL) return false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT) choice=false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT) choice=true;
      }
    }
    drawPopupPage();
    ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<count;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,width-inset*2,lineHeight},text[line],20,ui::SOFT);
    ui::Button(no,tr(danger?"Cancel":"No"),!choice);
    ui::Button(yes,tr(danger?danger:"Yes"),choice,danger?ui::RED:ui::INK);
    drawFooterHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static bool confirmBoxStatic(const char *title,std::initializer_list<const char*> lines,const char *danger){
  std::vector<std::string> translated;
  translated.reserve(lines.size());
  for(const char *line:lines)translated.emplace_back(uiText(line));
  const std::string shown=uiText(title);
  return confirmBox(shown.c_str(),translated,danger);
}

static std::string installedReleaseTag() {
  const std::string built=LauncherUpdate_BuiltReleaseTag();
  const std::string stored=storeGet(g_global,"Wrapper/InstalledReleaseTag","");
  if(stored.empty()) return built;
  return LauncherUpdate_IsNewer(stored,built)?stored:built;
}

static std::string cleanReleaseNotes(const std::string &notes) {
  std::string text;
  for(char value:notes) if(value!='\r') text+=value=='\t'||((unsigned char)value<0x20&&value!='\n')?' ':value;
  while(!text.empty()&&(text.back()=='\n'||text.back()==' ')) text.pop_back();
  return text;
}

static void requestLauncherExitAfterUpdate() {
  g_exitRequested=true;
}

static void runUpdateScreen() {
  if(!g_griddbReady){
    modalMessageStatic("Update check unavailable",{
      "The launcher could not initialize its network connection.",
      "Check the connection and try again."
    });
    return;
  }
  LauncherUpdateSnapshot initial=LauncherUpdate_GetSnapshot();
  if(initial.state==LauncherUpdateState::Idle)
    LauncherUpdate_StartCheck(installedReleaseTag());

  const SettingsPage open;
  int scroll=0;
  bool cancelRequested=false,installedSaved=false;
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()){
      LauncherUpdate_Cancel();
      return;
    }
    LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
    if(snapshot.state==LauncherUpdateState::ReadyToInstall){
      if(g_romfsReady){ romfsExit(); g_romfsReady=false; }
      LauncherUpdate_InstallDownloaded(g_launcherNroPath);
      snapshot=LauncherUpdate_GetSnapshot();
      if(snapshot.state==LauncherUpdateState::Error&&!g_romfsReady&&R_SUCCEEDED(romfsInit()))
        g_romfsReady=true;
    }
    if(snapshot.state==LauncherUpdateState::Installed&&!installedSaved){
      storeSet(g_global,"Wrapper/InstalledReleaseTag",snapshot.release.tag.c_str());
      storeSave(g_global,LAUNCHER_INI);
      g_updateNoticeTag.clear();
      installedSaved=true;
    }

    const SDL_FRect panel=pagePanel();
    const float bodyX=panel.x+30,bodyY=panel.y+76,bodyWidth=panel.w-60;
    const bool downloading=snapshot.state==LauncherUpdateState::Downloading;
    const float lineHeight=ui::LineHeight(18);
    const int visibleLines=(int)((panel.y+panel.h-(downloading?84:24)-bodyY)/lineHeight);
    const auto wrappedLines=ui::Wrap(snapshot.release.notes.empty()?uiText("No release notes were provided."):
                                     cleanReleaseNotes(snapshot.release.notes),bodyWidth-20,18);
    const int maxScroll=std::max(0,(int)wrappedLines.size()-visibleLines);
    scroll=std::max(0,std::min(scroll,maxScroll));

    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0; TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP) scroll=std::min(maxScroll,scroll+std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_SCROLL_DOWN) scroll=std::max(0,scroll-std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_TAP&&ty<ui::TOP-8&&!downloading&&snapshot.state!=LauncherUpdateState::Installed) return;
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) scroll=std::max(0,scroll-1);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) scroll=std::min(maxScroll,scroll+1);
      else if(event.cbutton.button==BTN_CANCEL){
        if(snapshot.state==LauncherUpdateState::Downloading){ LauncherUpdate_Cancel(); cancelRequested=true; }
        else if(snapshot.state!=LauncherUpdateState::Installed) return;
      } else if(event.cbutton.button==BTN_CONFIRM){
        if(snapshot.state==LauncherUpdateState::UpdateAvailable){
          if(LauncherUpdate_StartDownload(g_launcherNroPath)) cancelRequested=false;
        } else if(snapshot.state==LauncherUpdateState::Error||snapshot.state==LauncherUpdateState::Cancelled){
          cancelRequested=false;
          LauncherUpdate_StartCheck(installedReleaseTag());
        } else if(snapshot.state==LauncherUpdateState::Installed){
          requestLauncherExitAfterUpdate();
          return;
        }
      }
    }

    snapshot=LauncherUpdate_GetSnapshot();
    drawPageFrame("ARMSX2-nx Update",{},uiText("Installed")+" "+installedReleaseTag());
    ui::Round(panel,22,ui::TILE);
    std::string status;
    switch(snapshot.state){
      case LauncherUpdateState::Idle: status="Ready to check for updates"; break;
      case LauncherUpdateState::Checking: status="Checking GitHub for the latest release..."; break;
      case LauncherUpdateState::UpdateAvailable:
        status="Version "+snapshot.release.tag+" is available    Installed: "+installedReleaseTag(); break;
      case LauncherUpdateState::UpToDate:
        status="You are up to date    Installed: "+installedReleaseTag(); break;
      case LauncherUpdateState::Downloading:
        status=cancelRequested?"Cancelling download...":"Downloading "+snapshot.release.assetName; break;
      case LauncherUpdateState::ReadyToInstall: status="Preparing installation..."; break;
      case LauncherUpdateState::Installing: status="Installing update..."; break;
      case LauncherUpdateState::Installed: status="Update installed successfully - relaunch ARMSX2-nx manually"; break;
      case LauncherUpdateState::Cancelled: status="Update cancelled"; break;
      case LauncherUpdateState::Error: status=snapshot.error.empty()?"Update failed":snapshot.error; break;
    }
    ui::Line({bodyX,panel.y+20,bodyWidth,40},status,21,
      snapshot.state==LauncherUpdateState::Error?ui::WARNING:ui::BLUE,-1,true,true);
    for(int row=0;row<visibleLines&&scroll+row<(int)wrappedLines.size();row++)
      ui::Line({bodyX,bodyY+row*lineHeight,bodyWidth-20,lineHeight},wrappedLines[scroll+row],18,ui::SOFT);
    if(maxScroll>0){
      const float track=visibleLines*lineHeight,thumb=std::max(24.f,track*visibleLines/wrappedLines.size());
      ui::Round({panel.x+panel.w-14,bodyY+(track-thumb)*scroll/maxScroll,4,thumb},2,ui::ACCENT);
    }

    if(snapshot.state==LauncherUpdateState::Downloading){
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const int percent=total?(int)std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      const float barY=panel.y+panel.h-34;
      ui::Progress({bodyX,barY,bodyWidth,12},total?(double)snapshot.downloaded/total:0.0);
      char progress[96];
      snprintf(progress,sizeof(progress),"%d%%  -  %.1f / %.1f MiB",percent,
        snapshot.downloaded/(1024.0*1024.0),total/(1024.0*1024.0));
      ui::Line({bodyX,barY-36,bodyWidth,28},progress,18,ui::SOFT,0);
      drawFooterHints({{"B","Cancel"}});
    } else {
      // A only means something in three of the states, and B nothing once the update is installed.
      const char *confirm=
        snapshot.state==LauncherUpdateState::UpdateAvailable?"Download":
        snapshot.state==LauncherUpdateState::Error||snapshot.state==LauncherUpdateState::Cancelled?"Retry":
        snapshot.state==LauncherUpdateState::Installed?"Exit":nullptr;
      std::vector<FootItem> hints;
      if(confirm) hints.push_back({"A",confirm});
      if(snapshot.state!=LauncherUpdateState::Installed) hints.push_back({"B","Back"});
      drawFooterHints(hints);
    }
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
}

static void pollUpdateNotification() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  if(snapshot.state==LauncherUpdateState::UpdateAvailable&&!snapshot.release.tag.empty()&&
     snapshot.release.tag!=g_updateNotifiedTag){
    g_updateNotifiedTag=snapshot.release.tag;
    g_updateNoticeTag=snapshot.release.tag;
    g_updateNoticeUntil=SDL_GetTicks()+9000;
  }
}

static void drawUpdateNotification() {
  if(g_updateNoticeTag.empty()||SDL_TICKS_PASSED(SDL_GetTicks(),g_updateNoticeUntil)){
    g_updateNoticeTag.clear();
    return;
  }
  const SDL_FRect box{SW-ui::Margin()-560,SH-ui::FOOTER_HEIGHT-104,560,88};
  ui::Shadow(box,22);
  ui::Round(box,22,ui::POPUP);
  ui::Symbol(ui::Icon::Download,box.x+42,box.y+box.h/2,36,ui::GREEN);
  ui::Line({box.x+78,box.y+12,box.w-100,34},"ARMSX2-nx "+g_updateNoticeTag,21,ui::INK,-1,true,true);
  ui::Line({box.x+78,box.y+44,box.w-100,28},uiText("Open Settings > Launcher > Check for Updates"),17,ui::SOFT,-1,true);
}

static bool biosPresent() {
  const std::string folder=BIOS_DIR;
  const std::string selected=iniGet("Filenames/BIOS","");
  if(!selected.empty()&&regularFileExists(selected.find(":/")!=std::string::npos?selected:join(folder,selected)))
    return true;
  DIR *d = opendir(folder.c_str());
  if (!d) return false;
  bool found = false;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    // A PS2 BIOS dump is 4 MiB or more (not a readme, or a PS1 BIOS).
    struct stat st;
    if (stat(join(folder,e->d_name).c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 4*1024*1024) {
      found = true; break;
    }
  }
  closedir(d);
  return found;
}

// The requested size is in 720p logical units, but the image is presented at the
// real output resolution: decode straight to output pixels so docked mode is not
// an upscale of a 720p decode.
static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect) {
  if(width<1||height<1) return nullptr;
  const float scale=g_uiScale>0.0f?g_uiScale:1.0f;
  int pixelWidth=std::max(1,(int)std::lround(width*scale));
  int pixelHeight=std::max(1,(int)std::lround(height*scale));
  SDL_Surface *source=IMG_Load(path.c_str());
  if(!source) return nullptr;
  if(preserveAspect){
    const SDL_Rect fitted=fitArtworkRect(source->w,source->h,{0,0,pixelWidth,pixelHeight});
    pixelWidth=fitted.w;pixelHeight=fitted.h;
  }
  SDL_Surface *scaled=SDL_CreateRGBSurfaceWithFormat(0,pixelWidth,pixelHeight,32,SDL_PIXELFORMAT_RGBA32);
  if(!scaled){ SDL_FreeSurface(source); return nullptr; }
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;
  SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  bool ok=SDL_BlitScaled(source,nullptr,scaled,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);
  SDL_FreeSurface(source);
  if(!ok){ SDL_FreeSurface(scaled); return nullptr; }
  SDL_Texture *texture=SDL_CreateTextureFromSurface(g_ren,scaled);
  SDL_FreeSurface(scaled);
  if(texture) SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  return texture;
}

// One shared geometry for every per-game detail screen: a portrait cover on the
// left, a content column beside it. PS2 box art is 2:3, matching the grid cells.
// A picture beside a page's content.
static SDL_FRect artworkPanel(){ return {ui::Margin(),ui::TOP,300,430}; }
static SDL_FRect contentPanel(){
  const SDL_FRect art=artworkPanel();
  const float x=art.x+art.w+18;
  return {x,ui::TOP,SW-ui::Margin()-x,SH-ui::TOP-ui::FOOTER_HEIGHT-22};
}
static void drawArtworkPreview(SDL_Texture *texture,const SDL_FRect &panel,const std::string &missing,bool selected=false){
  ui::Panel(panel,selected);
  const SDL_FRect picture{panel.x+20,panel.y+20,panel.w-40,panel.h-40};
  ui::Round(picture,12,ui::FAINT);
  if(texture){
    SDL_SetTextureAlphaMod(texture,255); SDL_SetTextureColorMod(texture,255,255,255);
    ui::Picture(texture,picture,12,false);
  } else ui::Wrapped(picture.x+10,picture.y+picture.h/2-ui::LineHeight(20),picture.w-20,missing,20,3,ui::SOFT,0);
}
static void drawGamePreview(Game &game){
  g_cover_budget=1; ensureCover(game);
  drawArtworkPreview(game.cover,artworkPanel(),tr("NO COVER"));
}
static const char *gridDbErrorText(int result) {
  if(result==GRIDDB_NO_KEY) return "The SteamGridDB API key was rejected.";
  if(result==GRIDDB_NO_NET) return "Could not connect to SteamGridDB.";
  if(result==GRIDDB_NOT_FOUND) return "No matching artwork was found.";
  return "SteamGridDB returned an unexpected error.";
}

static int chooseCoverArtwork(const std::vector<GridDbArtwork> &artworks,const char *gameName,bool background=false) {
  if(artworks.empty()) return -1;
  const int count=(int)artworks.size();
  const SDL_FRect previewPanel=background?SDL_FRect{ui::Margin(),ui::TOP,680,383}:artworkPanel();
  const float listX=previewPanel.x+previewPanel.w+18;
  const SDL_FRect area{listX,ui::TOP,SW-ui::Margin()-listX,contentPanel().h};
  const std::string temporary=std::string(COVERS_DIR)+"/.sgdb-preview.img";
  int sel=0;
  SDL_Texture *preview=nullptr;
  bool previewFailed=false;
  ui::List list;
  const auto row=[&](int index){
    ui::Row item;
    item.label=uiText("Artwork")+" "+std::to_string(index+1);
    if(artworks[index].width>0&&artworks[index].height>0)
      item.value=std::to_string(artworks[index].width)+"x"+std::to_string(artworks[index].height);
    return item;
  };
  const PageScope page([&]{
    drawPageFrame(uiText(background?"Choose background artwork":"Choose cover artwork"),gameName?gameName:"");
    drawArtworkPreview(preview,previewPanel,previewFailed?tr("Preview unavailable"):"");
    list.Layout(area,count);
    list.Draw(sel,row);
  });
  auto releasePreview=[&](){ if(preview) SDL_DestroyTexture(preview); preview=nullptr; remove(temporary.c_str()); };
  auto loadPreview=[&](int index){
    releasePreview(); previewFailed=false;
    const std::string &url=artworks[index].thumbnailUrl.empty()?artworks[index].url:artworks[index].thumbnailUrl;
    std::atomic_bool cancel{false};int result=GRIDDB_ERROR;
    runBusyTask("Loading artwork preview",gameName?gameName:"",
                [&]{result=griddb_download_image(url,temporary,&cancel);},&cancel);
    if(result==GRIDDB_OK) preview=loadScaledTexture(temporary,(int)previewPanel.w-40,(int)previewPanel.h-40,true);
    previewFailed=preview==nullptr; remove(temporary.c_str());
  };
  mkdir(COVERS_DIR,0777);
  loadPreview(0);
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()){ releasePreview(); return -1; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const int previous=sel;
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ releasePreview(); return -1; }
      // A touch only shows the artwork; the button or a second touch takes it.
      if(input.kind==RowInput::Choose&&sel==previous){ releasePreview(); return sel; }
      if(sel!=previous) loadPreview(sel);
    }
    g_page();
    drawFooterHints({{"A","Use artwork"},{"B",background?"Skip background":"Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

static void downloadCover(Game &g,const SDL_FRect &row) {
  std::string key=storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(key.empty()){
    char buffer[128];
    if(promptText("Enter your free SteamGridDB API key","",buffer,sizeof(buffer))){ key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI); }
    else { toastStatic("A SteamGridDB API key is required"); return; }
  }
  mkdir(COVERS_DIR,0777);
  std::string query=g.title;
  GridDbGameResult selectedGame;
  for(;;){
    std::vector<GridDbGameResult> matches;
    std::atomic_bool cancel{false}; int result=GRIDDB_NO_NET;
    runBusyTask("Searching SteamGridDB",query,[&]{ result=griddb_search_games(key,query,matches,&cancel); },&cancel);
    if(cancel.load(std::memory_order_acquire)) return;
    if(result==GRIDDB_NO_KEY){
      // As in the other ports' launchers: ask for the key again, then search again.
      char buffer[128];
      if(!promptText("SteamGridDB API key rejected",key.c_str(),buffer,sizeof(buffer))||!*buffer) return;
      key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI);
      continue;
    }
    if(result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND){ modalMessage(uiText("Cover search failed").c_str(),{gridDbErrorText(result)}); return; }
    std::vector<std::string> labels={"Custom search..."};
    for(const auto &match:matches) labels.push_back(match.name);
    std::vector<const char*> names; names.reserve(labels.size());
    for(const auto &label:labels) names.push_back(label.c_str());
    int gameIndex=dropdown(row,names.data(),(int)names.size(),-1);
    if(gameIndex<0) return;
    if(gameIndex==0){
      char custom[256];
      if(!promptText("Custom SteamGridDB search",query.c_str(),custom,sizeof(custom))) continue;
      std::string nextQuery=trim(custom); if(!nextQuery.empty()) query=std::move(nextQuery);
      continue;
    }
    selectedGame=matches[gameIndex-1]; break;
  }
  std::vector<GridDbArtwork> artworks;
  std::atomic_bool artworkCancel{false}; int result=GRIDDB_NO_NET;
  runBusyTask("Loading available artwork",selectedGame.name,
              [&]{ result=griddb_fetch_artworks(key,selectedGame.id,artworks,&artworkCancel); },&artworkCancel);
  if(artworkCancel.load(std::memory_order_acquire)) return;
  if(result!=GRIDDB_OK){ modalMessage(uiText("Artwork search failed").c_str(),{gridDbErrorText(result)}); return; }
  int artworkIndex=chooseCoverArtwork(artworks,selectedGame.name.c_str());
  if(artworkIndex<0) return;
  std::atomic_bool downloadCancel{false};
  runBusyTask("Downloading selected cover",selectedGame.name,[&]{
    result=griddb_download_image(artworks[artworkIndex].url,coverPath(g),&downloadCancel);
  },&downloadCancel);
  if(result!=GRIDDB_OK){
    if(!downloadCancel.load(std::memory_order_acquire)) toastStatic("Cover download failed");
    return;
  }
  reloadCover(g);
  storeSet(g_global,artworkKey(g,"GameId").c_str(),std::to_string(selectedGame.id).c_str());
  storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"false");
  storeSave(g_global,LAUNCHER_INI);
  if(downloadCancel.load(std::memory_order_acquire)) return;
  std::vector<GridDbArtwork> backgrounds;
  std::atomic_bool backgroundCancel{false};
  runBusyTask("Loading background artwork",selectedGame.name,[&]{
    result=griddb_fetch_backgrounds(key,selectedGame.id,backgrounds,&backgroundCancel);
  },&backgroundCancel);
  if(backgroundCancel.load(std::memory_order_acquire)) return;
  if(result==GRIDDB_NOT_FOUND){
    storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"true");
    storeSave(g_global,LAUNCHER_INI);
    toastStatic("Cover downloaded. No background artwork was found.");
    return;
  }
  if(result!=GRIDDB_OK){
    modalMessage(uiText("Background search failed").c_str(),{uiText("Cover downloaded"),uiText(gridDbErrorText(result))});
    return;
  }
  const int backgroundIndex=chooseCoverArtwork(backgrounds,selectedGame.name.c_str(),true);
  if(backgroundIndex<0){ toastStatic("Cover downloaded");return; }
  runBusyTask("Downloading selected background",selectedGame.name,[&]{
    result=griddb_download_image(backgrounds[backgroundIndex].url,backgroundPath(g),&backgroundCancel);
  },&backgroundCancel);
  if(result==GRIDDB_OK){ reloadBackground(g);toastStatic("Cover and background downloaded"); }
  else if(!backgroundCancel.load(std::memory_order_acquire))
    modalMessage(uiText("Background download failed").c_str(),{uiText("Cover downloaded"),uiText(gridDbErrorText(result))});
}

static void importCoverFromFile(Game &g) {
  const std::string selected=browseCoverImage(parentFolder(g.path));
  if(selected.empty()) return;
  mkdir(COVERS_DIR,0777);
  const std::string destination=coverPath(g),temporary=destination+".tmp";
  std::atomic_bool cancel{false};bool imported=false;std::string reason,detail;
  runBusyTask("Importing local cover",fileNameOf(selected),[&]{
    const auto fail=[&](const char *message,const char *technical=nullptr){reason=message;if(technical)detail=technical;remove(temporary.c_str());};
    struct stat sourceInfo{};
    if(cancel.load())return;
    if(stat(selected.c_str(),&sourceInfo)!=0||!S_ISREG(sourceInfo.st_mode)){fail("The selected cover file is unavailable.",strerror(errno));return;}
    if(sourceInfo.st_size<1||(uint64_t)sourceInfo.st_size>32ull*1024*1024){fail("The selected cover file is too large.");return;}
    if(!recoverAtomicFile(destination)){fail("ARMSX2-nx could not prepare the cover file safely.",strerror(errno));return;}
    using Surface=std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)>;
    Surface source{IMG_Load(selected.c_str()),SDL_FreeSurface};
    if(!source){fail("The selected file is not a supported image.",IMG_GetError());return;}
    if(source->w<=0||source->h<=0||source->w>8192||source->h>8192||
       (uint64_t)source->w*(uint64_t)source->h>16ull*1024*1024){fail("The selected image dimensions are too large.");return;}
    if(cancel.load())return;
    Surface converted{SDL_ConvertSurfaceFormat(source.get(),SDL_PIXELFORMAT_RGBA32,0),SDL_FreeSurface};
    source.reset();
    if(!converted||IMG_SavePNG(converted.get(),temporary.c_str())!=0){fail("ARMSX2-nx could not convert the selected image to PNG.",IMG_GetError());return;}
    converted.reset();
    if(cancel.load()){remove(temporary.c_str());return;}
    Surface verify{IMG_Load(temporary.c_str()),SDL_FreeSurface};
    if(!verify||verify->w<=0||verify->h<=0){fail("ARMSX2-nx could not verify the converted cover.",IMG_GetError());return;}
    verify.reset();
    FILE *saved=fopen(temporary.c_str(),"rb+");
    if(!saved){fail("ARMSX2-nx could not save the converted cover.",strerror(errno));return;}
    const bool synced=fsync(fileno(saved))==0,closed=fclose(saved)==0;
    if(!synced||!closed){fail("ARMSX2-nx could not save the converted cover.",strerror(errno));return;}
    if(cancel.load()){remove(temporary.c_str());return;}
    if(!replaceAtomic(destination,temporary)){fail("ARMSX2-nx could not replace the current cover safely.",strerror(errno));return;}
    imported=true;
  },&cancel);
  if(imported){reloadCover(g);toastStatic("Cover imported");return;}
  if(cancel.load())return;
  modalMessage(uiText("Cover import failed").c_str(),{uiText(reason.empty()?"The selected cover could not be imported safely.":reason.c_str()),detail});
}

static void coverSettings(Game &g) {
  int selection=0;
  const SDL_FRect content=contentPanel();
  const SDL_FRect cards[2]={{content.x,content.y,content.w,206},{content.x,content.y+224,content.w,206}};
  static const char *titles[2]={"Download from SteamGridDB","Import cover from file"};
  static const char *kinds[2]={"Online artwork","Local image"};
  static const char *descriptions[2]={
    "Choose a game cover, then select optional background artwork for the Classic theme.",
    "Choose a PNG, JPEG, WebP or BMP image from the SD card. It is validated and saved safely as PNG."
  };
  const auto removeCustom=[&]{
    const std::string active=existingCoverPath(g);
    if(!regularFileExists(active)||!confirmBox(uiText("Remove custom cover?").c_str(),{
       uiText("The downloaded or imported cover will be deleted."),
       uiText("The game will show no cover until you download or import one.")},"Remove"))return;
    int error=0;
    if(remove(active.c_str())!=0&&errno!=ENOENT)error=errno;
    if(active!=coverPath(g))remove(coverPath(g).c_str());
    if(error)modalMessage(uiText("Cover removal failed").c_str(),{strerror(error)});
    else{fsdevCommitDevice("sdmc");reloadCover(g);toastStatic("Custom cover removed");}
  };
  bool hasCustom=regularFileExists(existingCoverPath(g));
  const PageScope page([&]{
    drawPageFrame(uiText("Cover settings"),g.title);
    drawGamePreview(g);
    for(int index=0;index<2;index++){
      const SDL_FRect &card=cards[index];const bool current=index==selection;
      ui::Panel(card,current);
      ui::Symbol(index?ui::Icon::Folder:ui::Icon::Download,card.x+42,card.y+42,44,index?ui::ORANGE:ui::BLUE);
      const float x=card.x+84,width=card.w-84-24;
      ui::Line({x,card.y+20,width,24},tr(kinds[index]),17,ui::SOFT);
      ui::Line({x,card.y+44,width,36},tr(titles[index]),23,ui::INK,-1,current,true);
      ui::Wrapped(x,card.y+92,width,tr(descriptions[index]),18,4,ui::SOFT);
    }
  });
  beginScreenFx();
  for(;;){
    if(!beginUiFrame())return;
    SDL_Event event;navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);int tx=0,ty=0;TouchKind touch=touchFeed(event,&tx,&ty);bool choose=false;
      if(touch==TOUCH_TAP){
        if(ty<ui::TOP-8)return;
        for(int index=0;index<2;index++)if(ui::Contains(cards[index],(float)tx,(float)ty)){selection=index;choose=true;}
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP)selection=0;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN)selection=1;
        else if(event.cbutton.button==BTN_CONFIRM)choose=true;
        else if(event.cbutton.button==BTN_Y&&hasCustom){removeCustom();hasCustom=regularFileExists(existingCoverPath(g));}
        else if(event.cbutton.button==BTN_CANCEL)return;
      }
      if(choose){if(selection==0)downloadCover(g,cards[0]);else importCoverFromFile(g);hasCustom=regularFileExists(existingCoverPath(g));}
    }
    g_page();
    if(hasCustom)drawFooterHints({{"A","Choose"},{"Y","Remove"},{"B","Back"}});
    else drawFooterHints({{"A","Choose"},{"B","Back"}});
    drawFadeIn();
    SDL_RenderPresent(g_ren);waitForNextFrame();
  }
}

static void downloadAllCovers() {
  std::string key=storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(key.empty()){
    char buffer[128];
    if(promptText("Enter your free SteamGridDB API key","",buffer,sizeof(buffer))){ key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI); }
    else { toastStatic("A SteamGridDB API key is required"); return; }
  }
  mkdir(COVERS_DIR,0777);
  struct CoverJob { std::string gameKey,title,cover,background; long id=0; };
  struct ArtworkResult { std::string gameKey; long id=0; bool cover=false,background=false,backgroundMissing=false; };
  std::vector<CoverJob> pending;
  for(const Game &game:g_games){
    const bool cover=!regularFileExists(existingCoverPath(game));
    const bool background=!regularFileExists(backgroundPath(game))&&
        strcmp(storeGet(g_global,artworkKey(game,"BackgroundMissing").c_str(),"false"),"true");
    if(cover||background)
      pending.push_back({game.key,game.title,cover?coverPath(game):std::string{},background?backgroundPath(game):std::string{},
                        strtol(storeGet(g_global,artworkKey(game,"GameId").c_str(),"0"),nullptr,10)});
  }
  if(pending.empty()){ toastStatic("All artwork already downloaded"); return; }
  std::atomic_bool cancel{false};
  std::atomic_int ok{0},fail{0};
  std::vector<ArtworkResult> downloaded;
  runBusyTask("Downloading artwork",std::to_string(pending.size())+" games queued",[&]{
    for(const auto &job:pending){
      if(cancel.load(std::memory_order_acquire)) break;
      ArtworkResult saved;saved.gameKey=job.gameKey;saved.id=job.id;
      int result=GRIDDB_OK;
      if(saved.id<=0){
        std::vector<GridDbGameResult> matches;
        result=griddb_search_games(key,job.title,matches,&cancel);
        if(result==GRIDDB_OK) saved.id=matches.front().id;
      }
      if(result!=GRIDDB_OK){
        if(result!=GRIDDB_CANCELLED) fail.fetch_add(1,std::memory_order_relaxed);
        continue;
      }
      bool failed=false;
      if(!job.cover.empty()){
        std::vector<GridDbArtwork> artworks;
        result=griddb_fetch_artworks(key,saved.id,artworks,&cancel);
        if(result==GRIDDB_OK) result=griddb_download_image(artworks.front().url,job.cover,&cancel);
        saved.cover=result==GRIDDB_OK;
        failed=result!=GRIDDB_OK&&result!=GRIDDB_CANCELLED;
      }
      if(!job.background.empty()&&!cancel.load(std::memory_order_acquire)){
        result=griddb_fetch_background(key,saved.id,job.background,&cancel);
        saved.background=result==GRIDDB_OK;saved.backgroundMissing=result==GRIDDB_NOT_FOUND;
        failed|=result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND&&result!=GRIDDB_CANCELLED;
      }
      if(saved.cover||saved.background) ok.fetch_add(1,std::memory_order_relaxed);
      if(failed) fail.fetch_add(1,std::memory_order_relaxed);
      downloaded.emplace_back(std::move(saved));
    }
  },&cancel);
  for(const auto &saved:downloaded) if(Game *game=findGameByKey(saved.gameKey)){
    storeSet(g_global,artworkKey(*game,"GameId").c_str(),std::to_string(saved.id).c_str());
    if(saved.background||saved.backgroundMissing)
      storeSet(g_global,artworkKey(*game,"BackgroundMissing").c_str(),saved.backgroundMissing?"true":"false");
    if(saved.cover) reloadCover(*game);
    if(saved.background) reloadBackground(*game);
  }
  storeSave(g_global,LAUNCHER_INI);
  char message[128]; snprintf(message,sizeof(message),tr("Artwork: %d updated, %d failed%s"),ok.load(),fail.load(),cancel.load()?tr(" (cancelled)"):"");
  toast(message);
}

#ifndef __SWITCH2__
static constexpr size_t SHORTCUT_ICON_COUNT=14;

static std::string shortcutIconDir(){ return std::string(FORWARDERS_DIR)+"/iconpick"; }

static void removeShortcutIcons(){
  const std::string folder=shortcutIconDir();
  for(size_t index=0;index<SHORTCUT_ICON_COUNT;index++) remove((folder+"/icon"+std::to_string(index)+".png").c_str());
  rmdir(folder.c_str());
}

// The game's cover and what SteamGridDB has for it. False when nothing was picked.
static bool pickShortcutIcon(Game &g,std::string &icon) {
  std::vector<std::string> paths;
  const std::string cover=existingCoverPath(g);
  if(regularFileExists(cover)) paths.push_back(cover);
  const std::string key=storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(!key.empty()){
    mkdir(FORWARDERS_DIR,0777); mkdir(shortcutIconDir().c_str(),0777);
    std::atomic_bool cancel{false}; int result=GRIDDB_OK;
    long id=strtol(storeGet(g_global,artworkKey(g,"GameId").c_str(),"0"),nullptr,10);
    std::vector<std::string> icons;
    runBusyTask("Fetching icons from SteamGridDB",g.title,[&]{
      if(id<=0){
        std::vector<GridDbGameResult> matches;
        result=griddb_search_games(key,g.title,matches,&cancel);
        if(result==GRIDDB_OK) id=matches.front().id;
      }
      if(result==GRIDDB_OK) result=griddb_fetch_icons(key,id,shortcutIconDir(),SHORTCUT_ICON_COUNT,icons,&cancel);
    },&cancel);
    if(cancel.load(std::memory_order_acquire)) return false;
    paths.insert(paths.end(),icons.begin(),icons.end());
    if(result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND){
      toastStatic(gridDbErrorText(result));
      if(paths.empty()) return false;
    }
  }
  if(paths.empty()){ toastStatic("No icon found - add a SteamGridDB key or download a cover first"); return false; }
  const int n=(int)paths.size();
  const int cols=std::min(n,5),rows=(n+cols-1)/cols;
  const SDL_FRect area{ui::Margin(),ui::TOP+8,SW-ui::Margin()*2,SH-ui::TOP-ui::FOOTER_HEIGHT-30};
  const float gap=24,cell=std::max(72.f,std::min({200.f,(area.w-(cols-1)*gap)/cols,(area.h-(rows-1)*gap)/rows}));
  const float x0=area.x+(area.w-cols*cell-(cols-1)*gap)/2,y0=area.y+std::max(0.f,(area.h-rows*cell-(rows-1)*gap)/2);
  std::vector<SDL_FRect> cells;
  for(int index=0;index<n;index++) cells.push_back({x0+index%cols*(cell+gap),y0+index/cols*(cell+gap),cell,cell});
  std::vector<SDL_Texture*> textures;
  for(const auto &path:paths) textures.push_back(loadScaledTexture(path,(int)cell,(int)cell));
  int sel=0,chosen=-1; bool done=false; beginScreenFx();
  while(!done&&beginUiFrame()){
    SDL_Event event; navRepeat();
    while(!done&&pollUiEvent(event)){
      pumpStick(event); int tx=0,ty=0; const TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP){ sel=std::min(n-1,sel+cols); continue; }
      if(touch==TOUCH_SCROLL_DOWN){ sel=std::max(0,sel-cols); continue; }
      if(touch==TOUCH_TAP){
        for(int index=0;index<n;index++) if(ui::Contains(cells[index],(float)tx,(float)ty)){ sel=chosen=index; done=true; }
        if(ty<ui::TOP-8) done=true;
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=(sel+1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: sel=(sel+n-1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: sel=ui::Nearest(cells,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: sel=ui::Nearest(cells,sel,-2); break;
        case BTN_CONFIRM: chosen=sel; done=true; break;
        case BTN_CANCEL: done=true; break;
      }
    }
    drawPageFrame(uiText("Choose an icon"),g.title);
    for(int index=0;index<n;index++){
      if(index==sel) ui::Ring(cells[index],16);
      ui::Round(cells[index],16,ui::TILE);
      if(textures[index]) ui::Picture(textures[index],cells[index],16,true);
      else ui::Line(cells[index],"?",32,ui::SOFT,0);
    }
    drawFooterHints({{"A","Use icon"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
  for(SDL_Texture *texture:textures) if(texture) SDL_DestroyTexture(texture);
  if(chosen<0) return false;
  icon=paths[chosen];
  return true;
}

// A HOME Menu shortcut that starts this game: its icon, name and author, then Create.
static void createGameShortcut(Game &g) {
  enum Item { ICON,NAME,AUTHOR,CREATE };
  std::string name=g.title,author="PalindromicBreadLoaf & naga",icon=existingCoverPath(g);
  if(!regularFileExists(icon)) icon.clear();
  const SDL_FRect content=contentPanel();
  const SDL_FRect iconPanel{ui::Margin(),ui::TOP,300,300};
  const std::vector<SDL_FRect> rects={iconPanel,{content.x,content.y,content.w,92},{content.x,content.y+104,content.w,92},
                                      {content.x,content.y+216,content.w,84}};
  constexpr int iconSize=260;
  SDL_Texture *iconTexture=icon.empty()?nullptr:loadScaledTexture(icon,iconSize,iconSize);
  int sel=ICON; bool done=false; beginScreenFx();
  const PageScope page([&]{
    drawPageFrame(uiText("Create HOME shortcut"),g.title);
    ui::Panel(rects[ICON],sel==ICON);
    const SDL_FRect picture{iconPanel.x+20,iconPanel.y+20,(float)iconSize,(float)iconSize};
    if(iconTexture) ui::Picture(iconTexture,picture,14,true);
    else { ui::Round(picture,14,ui::FAINT); ui::Line(picture,tr("Icon"),22,ui::SOFT,0); }
    const auto field=[&](int item,const char *label,const std::string &value){
      const SDL_FRect &rect=rects[item];
      ui::Panel(rect,sel==item);
      ui::Line({rect.x+28,rect.y+14,rect.w-90,24},tr(label),17,ui::SOFT);
      ui::Line({rect.x+28,rect.y+40,rect.w-90,36},value,23,ui::INK,-1,sel==item,true);
      ui::Symbol(ui::Icon::Edit,rect.x+rect.w-36,rect.y+rect.h/2,28,ui::SOFT);
    };
    field(NAME,"Name",name);
    field(AUTHOR,"Author",author);
    ui::Button(rects[CREATE],tr("Create shortcut"),sel==CREATE,ui::INK,ui::Icon::Home);
  });
  const auto edit=[](const char *header,std::string &value){
    char text[256];
    if(promptText(tr(header),value.c_str(),text,sizeof(text))) value=text;
  };
  const auto create=[&]{
    if(icon.empty()){ toastStatic("Pick an icon first"); return; }
    // (the shortcut finds the game by its library key)
    saveLibraryIdentities();
    const std::string launcherNro=resolveLauncherPath(g_launcherNroPath.c_str());
    char error[512]{}; bool created=false;
    runBusyTask("Creating HOME shortcut",g.title,[&]{
      created=forwarder_create_game(launcherNro,g.key,name,author,icon,error,sizeof(error));
    });
    launcherLog("HOME Menu shortcut for %s (%s): %s",g.title.c_str(),g.key.c_str(),created?"installed":error);
    if(created){ toastStatic("HOME shortcut installed"); done=true; }
    else modalMessage(uiText("Shortcut failed").c_str(),{error[0]?std::string(error):uiText("Unknown error")});
  };
  const auto activate=[&]{
    if(sel==ICON){
      if(pickShortcutIcon(g,icon)){
        if(iconTexture) SDL_DestroyTexture(iconTexture);
        iconTexture=loadScaledTexture(icon,iconSize,iconSize);
      }
    } else if(sel==NAME) edit("Name",name);
    else if(sel==AUTHOR) edit("Author",author);
    else create();
    beginScreenFx();
  };
  while(!done&&beginUiFrame()){
    SDL_Event event; navRepeat();
    while(!done&&pollUiEvent(event)){
      pumpStick(event); int tx=0,ty=0;
      if(touchFeed(event,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) done=true;
        else for(int item=ICON;item<=CREATE;item++) if(ui::Contains(rects[item],(float)tx,(float)ty)){ sel=item; activate(); break; }
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: if(sel>NAME) sel--; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: if(sel>ICON&&sel<CREATE) sel++; break;
        case BTN_CONFIRM: activate(); break;
        case BTN_CANCEL: done=true; break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==ICON?"Choose":sel==CREATE?"Create shortcut":"Edit"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
  if(iconTexture) SDL_DestroyTexture(iconTexture);
  removeShortcutIcons();
}
#endif

// The picture of a game's card: its background, or else its cover out of focus.
static ui::Card gameCard(Game &game){
  g_cover_budget=std::max(g_cover_budget,2);
  ensureCover(game,true);
  queueCoverDecode(game,true,true);
  if(game.background) game.backgroundUse=++g_coverUseSerial;
  for(SDL_Texture *texture:{game.cover,game.background}) if(texture){
    SDL_SetTextureAlphaMod(texture,255); SDL_SetTextureColorMod(texture,255,255,255);
  }
  static const char *regions[]={"","NTSC-U","PAL","NTSC-J"};
  ui::Card card;
  card.background=game.background;
  card.cover=game.cover;
  card.caption="PlayStation 2";
  card.title=game.title;
  card.detail=game.region>0&&game.region<4?regions[game.region]:"";
  card.missing=tr("NO COVER");
  return card;
}
static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool card);

static const float MENU_LARGE=580,MENU_GAP=18,MENU_HEIGHT=452;

// The large card, the tiles beside it, and the row below. The last one, Delete, is on the right.
enum GameMenuItem {
  MENU_LAUNCH, MENU_SETTINGS, MENU_FAVORITE, MENU_COVER,
#ifndef __SWITCH2__
  MENU_SHORTCUT,
#endif
  MENU_RENAME, MENU_CLEAR, MENU_DELETE, MENU_COUNT
};
static std::vector<ui::Tile> gameMenuItems(const Game &game){
  const bool favorite=g_favorites.count(game.key)!=0;
  return {{ui::Icon::Play,ui::INK,tr("Launch"),""},
          {ui::Icon::Settings,ui::BLUE,tr("Game settings"),tr(game.hasCfg?"This game":"Global settings")},
          {ui::Icon::Star,ui::ORANGE,tr("Favorite"),tr(favorite?"On":"Off"),favorite},
          {ui::Icon::Image,ui::VIOLET,tr("Cover settings"),""},
#ifndef __SWITCH2__
          {ui::Icon::Home,ui::GREEN,tr("Create HOME shortcut"),""},
#endif
          {ui::Icon::Edit,ui::INK,tr("Rename game"),""},
          {ui::Icon::Reset,ui::INK,tr("Clear game settings"),""},
          {ui::Icon::Delete,ui::RED,tr("Delete game"),""}};
}
static std::vector<SDL_FRect> gameMenuRects(const std::vector<ui::Tile> &items){
  const float tileWidth=(SW-ui::Margin()*2-MENU_LARGE-MENU_GAP*2)/2,tileHeight=(MENU_HEIGHT-MENU_GAP)/2;
  std::vector<SDL_FRect> rects{{ui::Margin(),ui::TOP,MENU_LARGE,MENU_HEIGHT}};
  constexpr int tiles=MENU_RENAME-MENU_SETTINGS;
  for(int index=0;index<tiles;index++){
    // A tile that is alone in its row fills it.
    const float width=index%2==0&&index+1==tiles?tileWidth*2+MENU_GAP:tileWidth;
    rects.push_back({ui::Margin()+MENU_LARGE+MENU_GAP+index%2*(tileWidth+MENU_GAP),ui::TOP+index/2*(tileHeight+MENU_GAP),width,tileHeight});
  }
  float x=ui::Margin();
  for(size_t index=rects.size();index<items.size();index++){
    const float width=ui::PillWidth(items[index].label);
    rects.push_back({index+1==items.size()?SW-ui::Margin()-width:x,ui::TOP+MENU_HEIGHT+20,width,60});
    x+=width+12;
  }
  return rects;
}
static void drawGameMenu(Game &game,int selection){
  const auto items=gameMenuItems(game);
  const auto rects=gameMenuRects(items);
  drawPageFrame(game.title,uiText("Game menu"));
  ui::Card card=gameCard(game);
  card.action=tr("Launch");
  drawGameBadges(game,ui::DrawCard(rects[0],card,selection==0),true);
  for(int index=1;index<(int)items.size();index++){
    if(index<MENU_RENAME) ui::DrawTile(rects[index],items[index],selection==index);
    else ui::DrawPill(rects[index],items[index],selection==index);
  }
}
static int perGameMenu(Game &g) {
  int sel=0;
  std::string gp = std::string(GAMECFG_DIR) + "/" + g.key + ".ini";
  std::string pathGp = std::string(GAMECFG_DIR) + "/" + g.pathKey + ".ini";
  std::string legacyGp = std::string(GAMECFG_DIR) + "/" + g.legacyKey + ".ini";
  if(regularFileExists(gp)) storeLoad(g_game,gp.c_str());
  else if(!g.pathKey.empty()&&regularFileExists(pathGp)) storeLoad(g_game,pathGp.c_str());
  else if(g.legacyUnique&&!g.legacyKey.empty()&&regularFileExists(legacyGp)) storeLoad(g_game,legacyGp.c_str());
  else g_game.kv.clear();
  migrateThreadChoices(g_game);
  const PageScope page([&]{ drawGameMenu(g,sel); });
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()) return 0;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      const auto rects=gameMenuRects(gameMenuItems(g));
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) return 0;
        for(int i=0;i<MENU_COUNT;i++) if(ui::Contains(rects[i],(float)tx,(float)ty)){
          sel=i;
          SDL_Event a; memset(&a,0,sizeof(a)); a.type=SDL_CONTROLLERBUTTONDOWN; a.cbutton.button=BTN_CONFIRM; SDL_PushEvent(&a);
          break;
        }
        continue;
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_UP: sel=ui::Nearest(rects,sel,-2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: sel=ui::Nearest(rects,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case BTN_CANCEL: return 0;
        case BTN_CONFIRM:
          if(sel==MENU_LAUNCH) return 1;
          else if(sel==MENU_SETTINGS){
            g_active=&g_game;
            g_settingsGamePath=g.path;
            runSettingsRoot(g.title.c_str());
            g_settingsGamePath.clear();
            g_active=&g_global;
            mkdir(GAMECFG_DIR,0777);
            bool saved=true;
            if(g_game.kv.empty()){
              if(remove(gp.c_str())!=0&&errno!=ENOENT) saved=false;
            } else saved=storeSave(g_game,gp.c_str());
            if(saved){ if(pathGp!=gp) remove(pathGp.c_str()); if(g.legacyUnique&&legacyGp!=gp) remove(legacyGp.c_str()); }
            g.hasCfg=saved&&!g_game.kv.empty();
            if(!saved) modalMessageStatic("Game settings",{"Could not save the per-game settings."});
          }
          else if(sel==MENU_RENAME){
            char buf[128];
            if(promptText("Rename game", g.title.c_str(), buf, sizeof(buf))){
              g.title = buf;
              storeSet(g_titles, g.key.c_str(), buf);
              if(!g.pathKey.empty()) storeRemove(g_titles,g.pathKey.c_str());
              if(g.legacyUnique&&!g.legacyKey.empty()) storeRemove(g_titles,g.legacyKey.c_str());
              storeSave(g_titles, TITLES_INI);
            }
          }
          else if(sel==MENU_COVER) coverSettings(g);
#ifndef __SWITCH2__
          else if(sel==MENU_SHORTCUT) createGameShortcut(g);
#endif
          else if(sel==MENU_FAVORITE){
            if(!g_favorites.erase(g.key)) g_favorites.insert(g.key);
            saveLibraryOrganization(); rebuildVisibleGames();
          }
          else if(sel==MENU_CLEAR&&confirmBoxStatic("Clear game settings?",{"This game's settings return to the global settings."},"Clear")){
            g_game.kv.clear(); remove(gp.c_str());
            if(!g.pathKey.empty()) remove(pathGp.c_str());
            if(g.legacyUnique&&!g.legacyKey.empty()) remove(legacyGp.c_str());
            g.hasCfg=false; toastStatic("Game settings cleared");
          }
          else if(sel==MENU_DELETE){
            if(confirmBox(uiText("Delete game?").c_str(), { g.title, "", uiText("This permanently deletes the game file from"),
                                            uiText("its storage device. This cannot be undone.") },"Delete")){
              if(remove(g.path.c_str())!=0){
                modalMessage(uiText("Delete failed").c_str(),{strerror(errno)});
                break;
              }
              remove(coverPath(g).c_str());
              remove(backgroundPath(g).c_str());
              storeRemovePrefix(g_global,("Artwork/"+g.key+"/").c_str());
              g_favorites.erase(g.key);saveLibraryOrganization();
              remove(gp.c_str());
              if(!g.pathKey.empty()){
                remove((std::string(COVERS_DIR)+"/"+g.pathKey+".png").c_str());
                remove(pathGp.c_str());
                storeRemove(g_titles,g.pathKey.c_str()); storeRemove(g_recent,g.pathKey.c_str());
              }
              if(g.legacyUnique&&!g.legacyKey.empty()){
                remove((std::string(COVERS_DIR)+"/"+g.legacyKey+".png").c_str());
                remove(legacyGp.c_str());
                storeRemove(g_titles,g.legacyKey.c_str());
                storeRemove(g_recent,g.legacyKey.c_str());
              }
              storeRemove(g_titles,g.key.c_str()); storeSave(g_titles,TITLES_INI);
              storeRemove(g_recent,g.key.c_str()); storeSave(g_recent,RECENT_INI);
              toastStatic("Game deleted");
              return 2;
            }
          }
          break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==MENU_LAUNCH?"Launch":"Select"},{"B","Back"}});
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextFrame();
  }
}

// ---------------------------------------------------------------------------
// First-launch setup progress
// ---------------------------------------------------------------------------
// The renderer's core is copied out of romfs on the first launch after an
// update. The copy stays on the UI thread and repaints between chunks; nothing
// is drawn until a byte is actually written, so an up-to-date install still
// launches instantly.
static long long   g_setupTotal=0,g_setupDone=0;
static int         g_setupPct=-1;
static bool        g_setupAborted=false;
static std::string g_setupDetail;

static void drawSetupProgress(int pct,const char *msg,const char *detail) {
  drawStatus(msg?msg:"",detail?detail:"",pct/100.0,std::to_string(pct)+"%");
  drawLauncherMark();
  presentUiNow();
}

// Repaints only when the whole-percent figure moves.
static void setupTick(long long bytes) {
  g_setupDone+=bytes;
  if(g_setupTotal<=0||g_setupAborted) return;
  const long long done=std::min(g_setupDone,g_setupTotal);
  const int pct=(int)(done*100/g_setupTotal);
  if(pct==g_setupPct) return;
  g_setupPct=pct;
  if(!beginUiFrame()){ g_setupAborted=true; return; }
  SDL_Event event; while(pollUiEvent(event)) pumpStick(event);
  drawSetupProgress(pct,uiText("Preparing the emulator").c_str(),g_setupDetail.c_str());
}

static long long setupFileBytes(const char *path) {
  struct stat st{};
  return stat(path,&st)==0&&S_ISREG(st.st_mode)?(long long)st.st_size:0;
}

static bool extractFromRomfs(const char *src, const char *dst, bool force=false) {

  struct stat ss{},ds{};
  if(stat(src,&ss)!=0||!S_ISREG(ss.st_mode)||!recoverAtomicFile(dst)) return false;
  if (!force && stat(dst,&ds)==0 && ds.st_size==ss.st_size) return true;
  std::string tmp = std::string(dst) + ".tmp";
  FILE *in=fopen(src,"rb"), *out=fopen(tmp.c_str(),"wb");
  if(!in||!out){ if(in)fclose(in); if(out)fclose(out); return false; }
  static char buf[1<<16]; size_t n; bool ok=true;
  while((n=fread(buf,1,sizeof(buf),in))>0){
    if(fwrite(buf,1,n,out)!=n){ ok=false; break; }
    setupTick((long long)n);
    if(g_setupAborted){ ok=false; break; }
  }
  if(ferror(in)) ok=false;
  if(fflush(out)!=0||fsync(fileno(out))!=0) ok=false;
  if(fclose(in)!=0) ok=false;
  if(fclose(out)!=0) ok=false;
  if(!ok){ remove(tmp.c_str()); return false; }
  struct stat temporary{};
  if(stat(tmp.c_str(),&temporary)!=0||temporary.st_size!=ss.st_size||!replaceAtomic(dst,tmp)){
    remove(tmp.c_str());
    return false;
  }
  return stat(dst,&ds)==0 && ds.st_size==ss.st_size;
}

static std::string readFirstLine(const std::string &path) {
  char line[256]={};
  FILE *file=fopen(path.c_str(),"r");
  if(!file) return {};
  if(!fgets(line,sizeof(line),file)) line[0]=0;
  fclose(file);
  return trim(line);
}

// The cores travel in this launcher's romfs (emu/<core>.nro, with emu/<core>.sha256 from the Makefile) and run from the
// SD card: the copy in .emu is replaced only when its marker does not hold this build's SHA-256 or its size differs.
static bool ensureEmu(const char *core) {
  const std::string source=std::string("romfs:/emu/")+core+".nro";
  const std::string destination=std::string(EMU_HOST_DIR)+"/"+core+".nro";
  const std::string marker=destination+".sha256";
  const std::string expected=readFirstLine(std::string("romfs:/emu/")+core+".sha256");
  struct stat sourceStat{},destinationStat{};
  if(stat(source.c_str(),&sourceStat)!=0){ launcherLog("not in romfs: %s",source.c_str()); return false; }
  if(!expected.empty()&&readFirstLine(marker)==expected&&
     stat(destination.c_str(),&destinationStat)==0&&destinationStat.st_size==sourceStat.st_size)
    return true;
  launcherLog("extracting %s (%lld bytes, sha256 %s)",core,(long long)sourceStat.st_size,expected.c_str());
  remove(marker.c_str());
  if(!extractFromRomfs(source.c_str(),destination.c_str(),true)) return false;
  return expected.empty()||writeAtomicText(marker,expected+"\n");
}

// The core's handoff: [Launch] Path (the game), Elf (the game's boot ELF, if any) and Launcher (this NRO, chainloaded
// when the game ends). The core reads it once and deletes it.
// The game's own settings follow [Launch] in the handoff; the core puts them above the game database.
#ifdef __SWITCH2__
// Minus on a game: it starts with a GameShare session, another console playing one of its controllers
static bool g_gameShareRequested=false;
#endif

static bool writeLaunchHandoff(const std::string &gamePath,const std::string &bootElf,const Store &overrides) {
  if(gamePath.find_first_of("\r\n")!=std::string::npos||bootElf.find_first_of("\r\n")!=std::string::npos||
     g_launcherNroPath.find_first_of("\r\n")!=std::string::npos)
    return false;
  std::string text="[Launch]\nPath = "+gamePath+"\nLauncher = "+g_launcherNroPath+"\n";
  if(!bootElf.empty()) text+="Elf = "+bootElf+"\n";
#ifdef __SWITCH2__
  if(g_gameShareRequested) text+="GameShare = true\n";
#endif
  std::vector<std::pair<std::string,std::string>> sections;
  for(const auto &entry:overrides.kv){
    // A setting a screen shows (CPU Boost and the account are global only), or a clamping mode's switches.
    const bool setting=(settingsTableKey(entry.k)||clampSwitchKey(entry.k))&&emulatorSettingsKey(entry.k)&&
                       entry.k!=CPU_BOOST_KEY&&!entry.k.starts_with("Achievements/");
    if(!setting||entry.v.find_first_of("\r\n")!=std::string::npos)
      continue;
    const size_t slash=entry.k.rfind('/');
    const std::string section=entry.k.substr(0,slash);
    auto it=std::find_if(sections.begin(),sections.end(),[&](const auto &item){ return item.first==section; });
    if(it==sections.end()) it=sections.insert(sections.end(),{section,{}});
    it->second+=entry.k.substr(slash+1)+" = "+entry.v+"\n";
  }
  for(const auto &[section,entries]:sections)
    text+="\n["+section+"]\n"+entries;
  return writeAtomicText(LAUNCH_INI,text);
}

// A game's launch: the global settings into inis/PCSX2.ini, the game's own through the handoff, the renderer's core out
// of romfs. False, after a message, when a step failed.
static bool prepareLaunch(const std::string &key,const std::string &pathKey,const std::string &legacyKey,
                          bool legacyUnique,const std::string &gamePath,std::string &emulatorNro) {
  launcherLog("launching %s",gamePath.c_str());
  Store effective=g_global;
  Store overrides;
  if(!key.empty()){
    std::string profile=std::string(GAMECFG_DIR)+"/"+key+".ini";
    if(!regularFileExists(profile)&&!pathKey.empty()) profile=std::string(GAMECFG_DIR)+"/"+pathKey+".ini";
    if(!regularFileExists(profile)&&legacyUnique&&!legacyKey.empty()) profile=std::string(GAMECFG_DIR)+"/"+legacyKey+".ini";
    storeLoad(overrides,profile.c_str());
    migrateThreadChoices(overrides);
    if(!overrides.kv.empty()) launcherLog("per-game settings: %s (%zu values)",profile.c_str(),overrides.kv.size());
  }
  const std::string bootElf=storeGet(overrides,BOOT_ELF_KEY,"");
#ifdef __SWITCH2__
  storeSet(effective,CPU_BOOST_KEY,
           !strcmp(storeGet(g_global,CPU_BOOST_KEY,"true"),"false")?"false":"true");
#endif
  applyGlobalRetroAchievementsSettings(effective);
  expandClampingModes(effective);
  expandClampingModes(overrides);
  storeSet(effective,"Pad1/Type","DualShock2");
  const auto frameGenerationOn=[&]{
    return !strcmp(storeGet(overrides,FRAMEGEN_KEY,storeGet(effective,FRAMEGEN_KEY,"false")),"true");
  };
  bool lsfgMissing=false;
  if(frameGenerationOn()&&!lsfgDllInstalled()){
    storeSet(effective,FRAMEGEN_KEY,"false");
    storeSet(overrides,FRAMEGEN_KEY,"false");
    lsfgMissing=true;
  }
  // The cores log to logs/emulog.txt, flushed every line on the Switch 2: the record of a crash.
  storeSet(effective,"Logging/EnableFileLogging","true");
  storeSet(effective,"Logging/EnableTimestamps","true");
  storeSet(effective,"Logging/EnableVerbose","false");
  // Sockets find the console's connection themselves; "Unset" (the core's default) is no network at all.
  storeSet(effective,"DEV9/Eth/EthDevice","Auto");
  for(Store *store:{&effective,&overrides}){
    const char *api=storeGet(*store,"DEV9/Eth/EthApi",nullptr);
    if(api&&strcmp(api,"Sockets")!=0&&strcmp(api,"Local Link")!=0) storeSet(*store,"DEV9/Eth/EthApi","Sockets");
  }
  // The renderer picks the core: Vulkan (14), OpenGL on nvc0 (12) or Zink (20), Drako3D/Deko3D (18) for anything else.
  std::string renderer=storeGet(overrides,RENDERER_KEY,storeGet(effective,RENDERER_KEY,"18"));
  if(renderer!="14"&&renderer!="12"&&renderer!="20") renderer="18";
  storeSet(overrides,RENDERER_KEY,renderer.c_str());
  const bool vulkan=renderer=="14";
  const bool opengl=renderer=="12"||renderer=="20";
  // LSFG 2x runs on Vulkan and Drako3D/Deko3D only.
  if(opengl){
    storeSet(effective,FRAMEGEN_KEY,"false");
    storeSet(overrides,FRAMEGEN_KEY,"false");
    lsfgMissing=false;
  }

#ifdef __SWITCH2__
  const char *nativeCore="armsx2_drako3d",*nativeRenderer="Drako3D";
#else
  const char *nativeCore="armsx2_deko3d",*nativeRenderer="Deko3D";
#endif
  const char *core=vulkan?"armsx2_vulkan":opengl?"armsx2_opengl":nativeCore;
  emulatorNro=std::string(EMU_HOST_DIR)+"/"+core+".nro";
  launcherLog("renderer %s, core %s",renderer=="14"?"Vulkan":renderer=="12"?"OpenGL (nvc0)":renderer=="20"?"OpenGL (Zink)":nativeRenderer,
              emulatorNro.c_str());
  const std::string source=std::string("romfs:/emu/")+core+".nro";
  setLauncherCpuBoost(true);
  g_setupTotal=setupFileBytes(source.c_str());
  g_setupDone=0; g_setupPct=-1; g_setupAborted=false;
  g_setupDetail=uiText(vulkan?"Vulkan core":opengl?"OpenGL core":(std::string(nativeRenderer)+" core").c_str());
  const bool haveEmulator=ensureEmu(core);
  g_setupDone=std::max(g_setupDone,g_setupTotal);
  if(g_setupPct>=0) setupTick(0);   // land on 100% before the screen goes away
  g_setupTotal=0;
  setLauncherCpuBoost(false);

  const bool configSaved=haveEmulator&&writeEmulatorSettings(effective);
  const bool handoffSaved=configSaved&&writeLaunchHandoff(gamePath,bootElf,overrides);
  launcherLog("core %s, PCSX2.ini %s, launch.ini %s",haveEmulator?"ready":"FAILED",
              configSaved?"written":"not written",handoffSaved?"written":"not written");
  if(!haveEmulator){
    if(regularFileExists(source))
      modalMessageStatic("Launch failed",{"Could not extract the emulator (SD full?)"});
    else
      modalMessageStatic("Launch failed",{"This launcher was built without the selected renderer's core."});
    return false;
  }
  if(!configSaved||!handoffSaved){
    modalMessageStatic("Launch failed",{"Could not write the launch configuration"});
    return false;
  }
  if(lsfgMissing)
    modalMessage(uiText("LSFG disabled for this launch").c_str(),
                 {uiText("Lossless.dll was not found."),uiText("Copy it to:"),LSFG_SHARED_DLL});
  return true;
}

static std::string libraryTabLabel(int tab){
  static const char *labels[]={"Recent","All games","Favorites"};
  return tab>=0&&tab<libraryTabCount()?uiText(labels[tab]):std::string{};
}

struct LibraryHeaderLayout {
  SDL_FRect bar;
  std::array<SDL_FRect,3> tabs;
  SDL_FRect settings;
};

static LibraryHeaderLayout libraryHeaderLayout(){
  LibraryHeaderLayout layout{};
  float x=ui::Margin()+5;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float width=60+(ui::TextWidth(libraryTabLabel(tab),19)+16)*g_libraryTabOpen[tab];
    layout.tabs[tab]={x,ui::HEADER_TOP+5,width,ui::HEADER_HEIGHT-10};
    x+=width;
  }
  layout.bar={ui::Margin(),ui::HEADER_TOP,x+5-ui::Margin(),ui::HEADER_HEIGHT};
  layout.settings={SW-ui::Margin()-ui::HEADER_HEIGHT,ui::HEADER_TOP,ui::HEADER_HEIGHT,ui::HEADER_HEIGHT};
  return layout;
}

// A tab, the settings (after the tabs), or -1.
static int libraryHeaderHit(int x,int y){
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  if(ui::Contains(layout.settings,(float)x,(float)y)) return libraryTabCount();
  for(size_t index=0;index<layout.tabs.size();index++)
    if(ui::Contains(layout.tabs[index],(float)x,(float)y)) return (int)index;
  return -1;
}

struct GLay { int cols, rows; float cw, chh, gapx, gapy, x0, y0, titleH; };
static GLay gridLayout(){
  GLay g;
  g.gapx=28; g.gapy=16; g.titleH=g_showGameTitles?28:0;
  const float top=ui::TOP+6,availH=SH-ui::FOOTER_HEIGHT-12-top,availW=SW-ui::Margin()*2;
  g.rows=g_gridRows;
  g.cols=g_gridColumns;
  const float maxCoverH=std::max(72.f,(availH-(g.rows-1)*g.gapy)/g.rows-g.titleH);
  const float maxCoverW=(availW-(g.cols-1)*g.gapx)/g.cols;
  g.chh=std::floor(std::min(maxCoverH,maxCoverW*3/2));
  g.cw=std::floor(g.chh*2/3);
  // What is left over a full row goes between its covers, unless that would pull them apart.
  if(g.cols>1) g.gapx+=std::min(24.f,(availW-g.cols*g.cw-(g.cols-1)*g.gapx)/(g.cols-1));
  g.x0=(SW-g.cols*g.cw-(g.cols-1)*g.gapx)/2;
  const float gridH=g.rows*(g.chh+g.titleH)+(g.rows-1)*g.gapy;
  g.y0=top+std::max(0.f,(availH-gridH)/2);
  return g;
}
static SDL_FRect gridRect(const GLay &layout,int row,int column){
  return {layout.x0+column*(layout.cw+layout.gapx),layout.y0+row*(layout.chh+layout.titleH+layout.gapy),layout.cw,layout.chh};
}
static void drawLibraryHeader(){
  const Uint32 now=SDL_GetTicks();
  const float dt=std::min(0.05f,(now-g_libraryAnimationTick)/1000.0f);
  g_libraryAnimationTick=now;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float target=tab==libraryTabIndex()?1.0f:0.0f;
    if(!g_uiAnimations) g_libraryTabOpen[tab]=target;
    else g_libraryTabOpen[tab]+=(target-g_libraryTabOpen[tab])*(1-std::exp(-18*dt));
    if(std::fabs(target-g_libraryTabOpen[tab])<0.004f) g_libraryTabOpen[tab]=target;
    else g_interactionAnimationUntil=now+100;
  }
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  ui::Round(layout.bar,ui::HEADER_HEIGHT/2,ui::TILE);
  static const ui::Icon icons[]={ui::Icon::Clock,ui::Icon::Grid,ui::Icon::Star};
  for(int tab=0;tab<libraryTabCount();tab++){
    const SDL_FRect &rect=layout.tabs[tab];
    const bool selected=tab==libraryTabIndex();
    if(selected) ui::Round(rect,rect.h/2,ui::INK);
    const SDL_Color color=selected?ui::ON_INK:ui::SOFT;
    ui::Symbol(icons[tab],rect.x+30,rect.y+rect.h/2,28,color);
    ui::Line({rect.x+52,rect.y,rect.w-60,rect.h},libraryTabLabel(tab),19,color);
  }
  ui::Panel(layout.settings,g_settingsFocused);
  ui::Symbol(ui::Icon::Settings,layout.settings.x+26,layout.settings.y+26,30,ui::INK);
}

// The recent games are shown by seven: one large, and the covers of six beside it.
static constexpr int RECENT_PAGE=7;
static SDL_FRect recentRect(int slot){
  constexpr float top=118,gap=18,height=460;
  const float title=g_showGameTitles?27:0;
  const float coverHeight=std::floor((height-gap)/2-title),coverWidth=std::floor(coverHeight*2/3);
  const float covers=3*coverWidth+2*gap,left=SW-ui::Margin()-covers;
  if(slot==0) return {ui::Margin(),top,left-gap-ui::Margin(),height};
  return {left+(slot-1)%3*(coverWidth+gap),top+(slot-1)/3*((height-gap)/2+gap),coverWidth,coverHeight};
}
static int recentMove(int selection,int direction){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  std::vector<SDL_FRect> rects;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++) rects.push_back(recentRect(index-first));
  const int next=first+ui::Nearest(rects,selection-first,direction);
  if(next==selection&&direction==1&&first+RECENT_PAGE<count) return first+RECENT_PAGE;
  if(next==selection&&direction==-1&&first) return first-RECENT_PAGE+3;
  return next;
}

static int gridHitTest(int px,int py,int top,int selection){
  const int n=(int)g_visibleGames.size();
  if(g_libraryView==LibraryView::Recent){
    const int first=selection/RECENT_PAGE*RECENT_PAGE;
    for(int index=first;index<std::min(n,first+RECENT_PAGE);index++)
      if(ui::Contains(recentRect(index-first),(float)px,(float)py)) return index;
    return -1;
  }
  const GLay layout=gridLayout();
  for(int r=0;r<layout.rows;r++) for(int c=0;c<layout.cols;c++){
    const int index=(top+r)*layout.cols+c;
    SDL_FRect rect=gridRect(layout,r,c);
    rect.h+=layout.titleH;
    if(index<n&&ui::Contains(rect,(float)px,(float)py)) return index;
  }
  return -1;
}

static void drawStar(float x,float y,float size,SDL_Color color){
  SDL_Vertex vertices[30];
  for(int i=0;i<10;i++){
    const auto point=[&](int index){
      const float radius=size/2*(index%2?0.45f:1.f),angle=index*6.2831853f/10-1.5707963f;
      return SDL_FPoint{x+std::cos(angle)*radius,y+std::sin(angle)*radius};
    };
    vertices[i*3]={{x,y},color,{0,0}};
    vertices[i*3+1]={point(i),color,{0,0}};
    vertices[i*3+2]={point(i+1),color,{0,0}};
  }
  SDL_RenderGeometry(g_ren,nullptr,vertices,30,nullptr,0);
}

static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool card){
  constexpr SDL_Color back{8,14,26,225};
  const float inset=card?18:picture.w<110?6:10,size=picture.w<110?24:30;
  if(g_showRegionFlags&&game.region>0&&g_flag[game.region]){
    const float width=std::min(36.f,picture.w*.26f);
    const SDL_FRect flag{picture.x+inset,picture.y+inset,width,width*2/3};
    SDL_RenderCopyF(g_ren,g_flag[game.region],nullptr,&flag);
  }
  if(card) return;
  if(g_showCustomSettingsBadges&&game.hasCfg){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+inset,size,size};
    ui::Round(badge,size/2,back);
    ui::Symbol(ui::Icon::Settings,badge.x+size/2,badge.y+size/2,size*.73f,ui::INK);
  }
  if(g_favorites.count(game.key)){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+picture.h-size-inset,size,size};
    ui::Round(badge,size/2,back);
    drawStar(badge.x+size/2,badge.y+size/2,size*.6f,ui::ORANGE);
  }
}

static void drawLibraryCover(Game &game,const SDL_FRect &rect,bool selected){
  const float radius=rect.w<110?10:14;
  ensureCover(game,true);
  if(selected) ui::Ring(rect,radius);
  ui::Round(rect,radius,{22,32,52,255});
  if(game.cover){
    const Uint32 elapsed=SDL_GetTicks()-game.coverAt;
    SDL_SetTextureAlphaMod(game.cover,!g_uiAnimations||elapsed>=180?255:(Uint8)(255*elapsed/180));
    SDL_SetTextureColorMod(game.cover,255,255,255);
    ui::Picture(game.cover,rect,radius,false);
  } else ui::Wrapped(rect.x+10,rect.y+rect.h/2-ui::LineHeight(17),rect.w-20,tr("NO COVER"),17,2,ui::SOFT,0);
  drawGameBadges(game,rect,false);
}

static SDL_FRect libraryEmptyActionRect(){ return {SW/2-150.f,SH/2+26.f,300,56}; }

static void drawLibraryEmpty(){
  const bool scanning=g_libraryScan!=nullptr&&g_games.empty();
  const char *title=scanning?"Loading game library...":g_libraryView==LibraryView::Recent?"Nothing played yet":
      g_libraryView==LibraryView::Favorites?"No favorites yet":"No games found";
  const char *description=scanning?"The first page will appear as soon as it is ready.":
      g_libraryView==LibraryView::Recent?"Games you launch appear here, most recent first.":
      g_libraryView==LibraryView::Favorites?"Mark games as favorites from their game menu.":
      "Add game folders in Settings to populate your library.";
  const float width=SW-ui::Margin()*2;
  ui::Line({ui::Margin(),SH/2-90.f,width,44},tr(title),32,ui::INK,0,false,true);
  ui::Line({ui::Margin(),SH/2-36.f,width,30},tr(description),20,ui::SOFT,0);
  const SDL_FRect action=libraryEmptyActionRect();
  ui::Panel(action,!g_settingsFocused);
  ui::Line(action,tr(g_libraryView==LibraryView::All?"Settings":"All games"),20,ui::INK,0);
}

static void drawRecent(int selection){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++){
    Game &game=*visibleGame(index);
    const SDL_FRect rect=recentRect(index-first);
    const bool current=index==selection&&!g_settingsFocused;
    if(index==first){
      drawGameBadges(game,ui::DrawCard(rect,gameCard(game),current),true);
      continue;
    }
    drawLibraryCover(game,rect,current);
    if(g_showGameTitles) ui::Line({rect.x-4,rect.y+rect.h+4,rect.w+8,24},game.title,16,current?ui::INK:ui::SOFT,0,current);
  }
  const int pages=(count+RECENT_PAGE-1)/RECENT_PAGE;
  for(int page=0;pages>1&&page<pages;page++)
    ui::Round({SW/2-pages*9.f+page*18,602,10,10},5,page==selection/RECENT_PAGE?ui::INK:SDL_Color{180,197,216,90});
  for(int index=first+RECENT_PAGE;index<std::min(count,first+RECENT_PAGE*2);index++) ensureCover(*visibleGame(index));
}

// The library, without its hints.
static void drawLibrary(int selection,int top){
  g_cover_budget=COVER_REQUEST_BUDGET;
  Game *selected=visibleGame(selection);
  g_backgroundTarget=selected?selected->key:std::string{};
  clearUiBackground();
  if(g_launcherTheme==LauncherTheme::Classic){
    for(int direction:{-1,1}) if(Game *neighbor=visibleGame(selection+direction))
      queueCoverDecode(*neighbor,false,true);
  }
  if(selected) ensureCover(*selected,true);
  const int count=(int)g_visibleGames.size();
  drawLibraryHeader();
  if(!count) drawLibraryEmpty();
  else if(g_libraryView==LibraryView::Recent) drawRecent(selection);
  else {
    const GLay layout=gridLayout();
    const int per=layout.cols*layout.rows;
    for(int row=0;row<layout.rows;row++) for(int column=0;column<layout.cols;column++){
      const int index=(top+row)*layout.cols+column;
      if(index>=count) continue;
      Game &game=*visibleGame(index);
      const SDL_FRect rect=gridRect(layout,row,column);
      const bool current=index==selection&&!g_settingsFocused;
      drawLibraryCover(game,rect,current);
      if(g_showGameTitles) ui::Line({rect.x-4,rect.y+rect.h+4,rect.w+8,24},game.title,16,current?ui::INK:ui::SOFT,0,current);
    }
    const int prefetchStart=(selection/per+1)*per;
    for(int index=prefetchStart;index<std::min(count,prefetchStart+per);index++) ensureCover(*visibleGame(index));
  }
  drawUpdateNotification();
}

static void renderGrid(int selection,int top){
  drawLibrary(selection,top);
  if(g_settingsFocused) drawFooterHints({{"A","Open"},{"B","Back"}});
#ifdef __SWITCH2__
  else if(!g_visibleGames.empty()) drawFooterHints({{"A","Launch"},{"Y","Game menu"},{"-","GameShare"},{"+","Settings"},{"B","Quit"}});
#else
  else if(!g_visibleGames.empty()) drawFooterHints({{"A","Launch"},{"Y","Game menu"},{"+","Settings"},{"B","Quit"}});
#endif
  else drawFooterHints({{"A","Open"},{"+","Settings"},{"B","Quit"}});
  drawFadeIn(); SDL_RenderPresent(g_ren);
}
static int gridNav(int sel,int dx,int dy,int cols,int rows,int n){
  if(n<=0) return 0;
  int per=cols*rows, page=sel/per, pos=sel%per, cr=pos/cols, cc=pos%cols;
  auto clamp=[&](int i){ return i>=n? n-1 : (i<0?0:i); };
  if(dx>0){
    if(cc<cols-1 && page*per+cr*cols+cc+1 < n) return page*per+cr*cols+cc+1;
    if((page+1)*per < n) return clamp((page+1)*per + cr*cols);
    return sel;
  }
  if(dx<0){
    if(cc>0) return sel-1;
    if(page>0) return clamp((page-1)*per + cr*cols + (cols-1));
    return sel;
  }
  if(dy>0){
    if(cr<rows-1 && page*per+(cr+1)*cols+cc < n) return page*per+(cr+1)*cols+cc;
    return sel;
  }
  if(dy<0){
    if(cr>0) return sel-cols;
    return sel;
  }
  return sel;
}

static int gridPage(int sel,int dir,int cols,int rows,int n){
  if(n<=0) return 0;
  int per=cols*rows, pos=sel%per, maxpage=(n-1)/per;
  int np=sel/per + dir; if(np<0) np=0; if(np>maxpage) np=maxpage;
  int i=np*per+pos; return i>=n? n-1 : i;
}

static bool ensureDirectory(const char *path) {
  if(mkdir(path,0777)==0) return true;
  if(errno!=EEXIST) return false;
  struct stat st{};
  return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

// Lossless.dll in ARMSX2-nx's own folder moves to the shared one, unless that one has it already.
static void shareLsfgDll() {
  (void)ensureDirectory("sdmc:/config");
  (void)ensureDirectory(LSFG_SHARED_DIR);
  if(!regularFileExists(LSFG_SHARED_DLL)&&regularFileExists(LSFG_DLL)) rename(LSFG_DLL,LSFG_SHARED_DLL);
  rmdir(LSFG_DIR); // stays while anything is in it
}

static void cleanupLauncher() {
  LauncherUpdate_Shutdown();
  stopGameScan();
  stopCoverDecodeWorker();
  // (the shares' connections close before the network goes)
  SwitchStorage::SetUsbStatusCallback(nullptr);
  stopAutoMountShares();
  SwitchStorage::Shutdown();
  saveLibraryIdentities();
  for(auto &game:g_games) releaseGameArtwork(game);
  clearTextCaches();
  for(int index=1;index<4;index++){ if(g_flag[index]) SDL_DestroyTexture(g_flag[index]); g_flag[index]=nullptr; }
  ui::Shutdown();
  if(g_logo) SDL_DestroyTexture(g_logo);
  g_logo=nullptr;
  if(g_glowTexture) SDL_DestroyTexture(g_glowTexture);
  g_glowTexture=nullptr;
  closeLauncherFonts();
  g_loadedFontType=PlSharedFontType_Total;
  if(g_plReady) plExit();
  g_plReady=false;
  uiAudioShutdown();
  closeController();
  if(g_ren) SDL_DestroyRenderer(g_ren);
  if(g_win) SDL_DestroyWindow(g_win);
  g_ren=nullptr; g_win=nullptr;
  if(g_imgReady) IMG_Quit();
  if(g_ttfReady) TTF_Quit();
  if(g_sdlReady) SDL_Quit();
  g_imgReady=g_ttfReady=g_sdlReady=false;
  if(g_griddbReady) griddb_global_exit();
  g_griddbReady=false;
  if(g_storageSocketReady) socketExit();
  g_storageSocketReady=false;
  if(g_romfsReady) romfsExit();
  g_romfsReady=false;
#ifndef __SWITCH2__
  shutdownUsbStorage();
#endif
}

static int startupFailure(const char *message) {
  launcherLog("startup failed: %s",message);
  if(g_sdlReady) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"ARMSX2-nx Launcher",message,g_win);
  cleanupLauncher();
  closeLauncherLog();
  return 1;
}

// Exiting goes back to the HOME Menu when the Switch's forwarder started the launcher: its loader names itself in the
// loader info (fwd/main.c).
static bool startedFromForwarder() {
#ifdef __SWITCH2__
  return false;
#else
  const char *info=envGetLoaderInfo();
  return info&&envGetLoaderInfoSize()>=10&&!memcmp(info,"ARMSX2-nx ",10);
#endif
}

#ifndef __SWITCH2__
// Started from the album applet (no game): too little memory for the cores, so the launcher only offers its HOME Menu
// forwarder, which runs it as an application with all four CPU cores.
static bool isAppletMode() {
  const AppletType type=appletGetAppletType();
  return type!=AppletType_Application&&type!=AppletType_SystemApplication;
}

static void runAppletInstaller() {
  enum class State { Ready,Installed,Failed };
  State state=State::Ready;
  std::string error;
  setLauncherLanguage("system");
  beginScreenFx();
  const SDL_FRect box=ui::PopupRect(ui::PopupWidth(900),430);
  const SDL_FRect button{box.x+60,box.y+box.h-64-44,box.w-120,64};
  while(beginUiFrame()){
    const auto install=[&]{
      char message[512]{}; bool installed=false;
      const std::string launcherNro=resolveLauncherPath(g_launcherNroPath.c_str());
      runBusyTask("Installing HOME Menu shortcut...","ARMSX2-nx",
                  [&]{ installed=forwarder_create_launcher(launcherNro,message,sizeof(message)); });
      state=installed?State::Installed:State::Failed;
      error=installed?std::string{}:(message[0]?message:"Unknown installation error");
      launcherLog("HOME Menu forwarder for %s: %s",launcherNro.c_str(),installed?"installed":error.c_str());
    };
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0; const TouchKind touch=touchFeed(event,&tx,&ty);
      const bool touched=touch==TOUCH_TAP&&ui::Contains(button,(float)tx,(float)ty);
      const bool confirm=event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CONFIRM;
      if((confirm||touched)&&state==State::Installed) return;
      if(confirm||touched) install();
      else if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) return;
    }
    const bool installed=state==State::Installed,failed=state==State::Failed;
    clearUiBackground();
    fillRect(0,0,SW,SH,{6,11,21,110});
    ui::Round(box,22,ui::TILE);
    const SDL_Color color=installed?ui::GREEN:failed?ui::RED:ui::BLUE;
    ui::Round({box.x+box.w/2-38,box.y+34,76,76},38,ui::TILE_SELECTED);
    ui::Symbol(installed?ui::Icon::Check:failed?ui::Icon::Info:ui::Icon::Home,box.x+box.w/2,box.y+72,44,color);
    const float x=box.x+60,width=box.w-120;
    ui::Line({x,box.y+126,width,44},tr(installed?"ARMSX2-nx was installed on the HOME Menu.":failed?"Installation failed":
             "ARMSX2-nx is running in applet mode."),27,ui::INK,0,true,true);
    if(installed) ui::Wrapped(x,box.y+182,width,tr("You can close this installer and launch ARMSX2-nx from HOME."),20,4,ui::SOFT,0);
    else if(failed) ui::Wrapped(x,box.y+182,width,error,20,4,ui::SOFT,0);
    else {
      const float height=ui::Wrapped(x,box.y+182,width,tr("Applet mode has limited memory and is not suitable for emulation."),20,2,ui::SOFT,0);
      ui::Wrapped(x,box.y+182+height,width,tr("Install a HOME Menu shortcut to run ARMSX2-nx with full memory and normal performance."),20,3,ui::SOFT,0);
    }
    ui::Button(button,tr(installed?"Exit":failed?"Try again":"Install ARMSX2-nx to HOME Menu"),true,ui::INK,installed?ui::Icon::Exit:ui::Icon::Download);
    if(installed) drawFooterHints({{"A","Exit"}});
    else drawFooterHints({{"A",failed?"Try again":"Install"},{"B","Exit"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextFrame();
  }
}

// A game's HOME Menu shortcut shows a black screen, not the library, until the game starts.
static void drawShortcutBootWait() {
  SDL_RenderSetClipRect(g_ren,nullptr);
  SDL_SetRenderDrawColor(g_ren,0,0,0,255);
  SDL_RenderClear(g_ren);
}

static void renderShortcutBootWait() {
  drawShortcutBootWait();
  SDL_RenderPresent(g_ren);
}

// The folder the game was last in goes first: its shortcut does not wait for the others.
static std::vector<std::string> shortcutScanOrder(std::vector<std::string> sources,const std::string &key) {
  for(const auto &record:g_libraryIdentities) if(record.id==key)
    std::stable_partition(sources.begin(),sources.end(),
                          [&](const std::string &source){ return pathAtOrBelow(record.canonicalPath,source); });
  return sources;
}

static bool usbSourceMissing(const std::vector<std::string> &sources) {
  return std::any_of(sources.begin(),sources.end(),[](const std::string &source){
    struct stat info{};
    return source.rfind("ums",0)==0&&stat(source.c_str(),&info)!=0;
  });
}
#endif

int main(int argc, char **argv){
#ifdef __SWITCH2__
  // 1920x1080 at 120 Hz handheld, the TV's resolution docked (switch/nx2/nx2_platform.h).
  nx2DisplayInit();
#endif
  openLauncherLog();
  launcherLog("ARMSX2-nx launcher %s",ARMSX2NX_VERSION);
  if(argc>=1&&argv[0]&&argv[0][0]){
    const std::string resolvedLauncherPath=resolveLauncherPath(argv[0]);
    if(!resolvedLauncherPath.empty()) g_launcherNroPath=resolvedLauncherPath;
  }
  launcherLog("launcher NRO: %s",g_launcherNroPath.c_str());
#ifndef __SWITCH2__
  // A game's HOME Menu shortcut (forwarder.cpp): -g and the game's library key
  std::string shortcutKey;
  for(int index=1;index+1<argc;index++) if(!strcmp(argv[index],"-g")){ shortcutKey=argv[index+1]; break; }
  if(!shortcutKey.empty()) launcherLog("HOME Menu shortcut: %s",shortcutKey.c_str());
#endif
  std::string updateRecoveryError;
  const bool updateRecoveryOk=LauncherUpdate_RecoverInstallation(g_launcherNroPath,updateRecoveryError);
  if(R_FAILED(romfsInit())){ launcherLog("romfsInit failed"); closeLauncherLog(); return 1; }
  g_romfsReady=true;
#ifdef __SWITCH2__
  // The program before this one in the process (the Homebrew Menu, or a Drako3D core on the way back) used the GPU:
  // Mesa needs a usable device and a new GSV root before SDL opens EGL.
  nx2MesaGpuRecover();
#else
  const bool appletMode=isAppletMode();
  if(appletMode) launcherLog("applet mode: HOME Menu forwarder installer");
  else {
    // (in the background: the drives are listed once mounted, and a library folder on one waits for it)
    initializeUsbStorage();
    launcherLog("USB storage %s",g_usbReady?"ready":"unavailable");
  }
#endif
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
  if(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMECONTROLLER)!=0) return startupFailure("SDL initialization failed.");
  g_sdlReady=true;
  uiAudioInit();
  if(TTF_Init()!=0) return startupFailure("Font initialization failed.");
  g_ttfReady=true;
  const int imageFlags=IMG_INIT_PNG|IMG_INIT_JPG;
  if((IMG_Init(imageFlags)&imageFlags)!=imageFlags) return startupFailure("Image initialization failed.");
  g_imgReady=true;
#ifdef __SWITCH2__
  // (the Switch 2's handheld screen is 1080p as well)
  g_win=SDL_CreateWindow("ARMSX2-nx",0,0,1920,1080,SDL_WINDOW_FULLSCREEN);
#else
  g_win=SDL_CreateWindow("ARMSX2-nx",0,0,1280,720,SDL_WINDOW_FULLSCREEN);
#endif
  if(!g_win) return startupFailure("Could not create the launcher window.");
  g_ren=SDL_CreateRenderer(g_win,-1,SDL_RENDERER_ACCELERATED|SDL_RENDERER_PRESENTVSYNC);
  if(!g_ren) return startupFailure("Could not create the launcher renderer.");
  SDL_RendererInfo rendererInfo{};
  g_presentVsync=SDL_GetRendererInfo(g_ren,&rendererInfo)==0&&
                 (rendererInfo.flags&SDL_RENDERER_PRESENTVSYNC)!=0;
  SDL_SetRenderDrawBlendMode(g_ren,SDL_BLENDMODE_BLEND);
  if(SDL_GetRendererOutputSize(g_ren,&g_outputW,&g_outputH)!=0)
    return startupFailure("Could not query the display size.");
  launcherLog("SDL renderer %s, output %dx%d",rendererInfo.name?rendererInfo.name:"?",g_outputW,g_outputH);
  // Establishes the fixed 1280x720 logical space; must run before the fonts and
  // the flag builder read g_uiScale.
  configureLauncherScale();
  ui::Init({g_ren,drawText,textWidth,textHeight});
#ifndef __SWITCH2__
  if(!shortcutKey.empty()) renderShortcutBootWait();
#endif
  if(SDL_Surface *logo=IMG_Load("romfs:/logo.png")){ g_logo=SDL_CreateTextureFromSurface(g_ren,logo); SDL_FreeSurface(logo); }
  makeFlags();
  for(int index=0;index<SDL_NumJoysticks();index++) if(SDL_IsGameController(index)){ openController(index); break; }

  setLauncherLanguage("system");
  if(R_FAILED(plInitialize(PlServiceType_User))) return startupFailure("System font service initialization failed.");
  g_plReady=true;
  if(!reloadLauncherFonts())
    return startupFailure("Could not load the system font.");

#ifndef __SWITCH2__
  if(appletMode){
    const char *directories[]={"sdmc:/switch",DATA_DIR,FORWARDERS_DIR};
    for(const char *directory:directories) (void)ensureDirectory(directory);
    runAppletInstaller();
    cleanupLauncher();
    closeLauncherLog();
    return 0;
  }
#endif

  g_griddbReady=griddb_global_init();
  if(!g_griddbReady&&R_SUCCEEDED(socketInitializeDefault())) g_storageSocketReady=true;
  launcherLog("network %s",g_griddbReady?"ready":"unavailable");
  const char *directories[]={"sdmc:/switch",DATA_DIR,INIS_DIR,LOGS_DIR,EMU_HOST_DIR,COVERS_DIR,GAMECFG_DIR,DEF_GAMEDIR,BIOS_DIR};
  for(const char *directory:directories) if(!ensureDirectory(directory)) return startupFailure("Could not create the ARMSX2-nx data directories.");
  shareLsfgDll();
  if(!updateRecoveryOk)
    modalMessage(uiText("Update recovery failed").c_str(),{updateRecoveryError,uiText("The installed launcher was left unchanged.")});

  struct stat configStat{};
  bool firstRun=stat(LAUNCHER_INI,&configStat)!=0;
  storeLoad(g_global,LAUNCHER_INI);
  const bool settingsAdded=populateMissingSettings() | dropRetiredSettings();
  const bool settingsNormalized=normalizeLauncherTheme(g_global) | normalizeRetroAchievementsStore(g_global);
  storeLoad(g_titles,TITLES_INI);
  storeLoad(g_recent,RECENT_INI);
  storeLoad(g_library,LIBRARY_INI);
  loadLibraryIdentities();
  loadLibraryOrganization();
  if(firstRun){
    g_active=&g_global;
    saveGameSources({DEF_GAMEDIR});
    storeSet(g_global,"Wrapper/SteamGridDBKey","");
    storeSet(g_global,"Wrapper/Language","system");
    storeSet(g_global,"Wrapper/UiSounds","true");
    storeSet(g_global,"Wrapper/Theme","animated");
    storeSet(g_global,"Wrapper/GridColumns","6");
    storeSet(g_global,"Wrapper/GridRows","2");
    storeSet(g_global,"Wrapper/ShowGameTitles","true");
    storeSet(g_global,"Wrapper/ShowRegionFlags","true");
    storeSet(g_global,"Wrapper/ShowCustomSettingsBadges","true");
    storeSet(g_global,"Wrapper/UiAnimations","true");
    storeSet(g_global,"Wrapper/CheckUpdatesAtBoot","true");
    storeSet(g_global,"Wrapper/InstalledReleaseTag",LauncherUpdate_BuiltReleaseTag());
    commitAll();
    if(!storeSave(g_global,LAUNCHER_INI)) return startupFailure("Could not create launcher.ini.");
    launcherLog("first run: launcher.ini created");
  } else {
    bool changed=settingsNormalized || settingsAdded;
    if(!storeHas(g_global,"Wrapper/GamePathCount")){ saveGameSources({DEF_GAMEDIR}); changed=true; }
    int columns=atoi(storeGet(g_global,"Wrapper/GridColumns","6"));
    int rows=atoi(storeGet(g_global,"Wrapper/GridRows","2"));
    if(columns<3||columns>8){ storeSet(g_global,"Wrapper/GridColumns","6"); changed=true; }
    if(rows<1||rows>3){ storeSet(g_global,"Wrapper/GridRows","2"); changed=true; }
    if(changed&&!storeSave(g_global,LAUNCHER_INI)) return startupFailure("Could not update launcher.ini.");
  }
  setLauncherLanguage(storeGet(g_global,"Wrapper/Language","system"));
  applyLauncherAppearance();
  uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
  startCoverDecodeWorker();
  std::vector<std::string> gamePaths=loadGameSources();
  for(const auto &path:gamePaths) launcherLog("game folder: %s",path.c_str());
  LauncherUpdate_SetWakeCallback(updaterWake,nullptr);
  SwitchStorage::SetUsbStatusCallback(storageStatusWake);
#ifdef __SWITCH2__
  startAutoMountShares();
  scanGames(gamePaths);
#else
  // (and the share a shortcut's game is on, even one that does not connect at startup)
  std::string shortcutPath;
  for(const auto &record:g_libraryIdentities) if(!shortcutKey.empty()&&record.id==shortcutKey) shortcutPath=record.canonicalPath;
  startAutoMountShares(shortcutPath);
  scanGames(shortcutScanOrder(gamePaths,shortcutKey));
#endif

  if(!biosPresent()) modalMessage(uiText("No PS2 BIOS found").c_str(),{uiText("Copy a PS2 BIOS dump into:"),
    toEmu(BIOS_DIR),"",uiText("Games will not boot until you add one.")});
  if(FILE *errorFile=fopen(LAUNCH_ERROR,"r")){
    std::vector<std::string> lines;
    char line[1024];
    while(lines.size()<12&&fgets(line,sizeof(line),errorFile)){
      std::string text=line;
      while(!text.empty()&&(text.back()=='\n'||text.back()=='\r')) text.pop_back();
      lines.push_back(text);
    }
    fclose(errorFile);
    remove(LAUNCH_ERROR);
    launcherLog("the last game did not start: %s",lines.empty()?"?":lines.front().c_str());
    lines.push_back("");
    lines.push_back(uiText("The emulator's log: logs/emulog.txt"));
    modalMessage(uiText("The game could not start").c_str(),lines);
  }

  int sel=0,top=0,rows=1;
  // Until the user picks something, an incoming scan batch is free to re-sort
  // under the cursor; once they have, the selection follows its stable key.
  bool keepLibrarySelection=false;
  bool running=true,launch=false,userExit=false;
  std::string launchKey,launchPathKey,launchLegacyKey,launchPath;
  bool launchLegacyUnique=false;
  auto selectGame=[&](Game &game){
    recordPlayed(game);
    launchKey=game.key;
    launchPathKey=game.pathKey;
    launchLegacyKey=game.legacyKey;
    launchLegacyUnique=game.legacyUnique;
    launchPath=game.path;
    launch=true;
    running=false;
  };

  bool checkUpdates=g_griddbReady&&strcmp(storeGet(g_global,"Wrapper/CheckUpdatesAtBoot","true"),"false")!=0;
#ifndef __SWITCH2__
  bool shortcutPending=!shortcutKey.empty();
  const Uint32 shortcutDeadline=SDL_GetTicks()+15000;
  if(shortcutPending) checkUpdates=false;
#endif
  if(checkUpdates) LauncherUpdate_StartCheck(installedReleaseTag());
#ifdef __SWITCH2__
  // Minus: the highlighted game with another Nintendo Switch or Switch 2 console as one of its players
  auto requestGameShare=[&](Game &game){
    if(!confirmBox(tr("GameShare"),{game.title,"",
         tr("Play this game with another Nintendo Switch or Nintendo Switch 2 console?"),
         "",
         tr("kaiHEN must be running in a game that supports GameShare.")})){
      beginScreenFx(); return;
    }
    g_gameShareRequested=true;
    selectGame(game);
  };
#endif
  auto changeLibraryTab=[&](int tab){
    selectLibraryTab(tab,sel);
    keepLibrarySelection=true;
    top=0;
  };
  auto openLibrarySettings=[&](){
    const std::vector<std::string> oldPaths=gamePaths;
    const std::string selected=visibleGame(sel)?visibleGame(sel)->key:std::string{};
    g_active=&g_global;
    runSettingsRoot(nullptr);
    storeSave(g_global,LAUNCHER_INI);
    gamePaths=loadGameSources();
    if(gamePaths!=oldPaths||g_rescanAfterSettings){
      scanGames(gamePaths);
      sel=top=0;
      keepLibrarySelection=false;
      g_rescanAfterSettings=false;
    } else sel=visibleIndexForKey(selected);
    beginScreenFx();
  };
  auto activateLibraryEmpty=[&](){
    if(g_libraryView==LibraryView::All) openLibrarySettings();
    else changeLibraryTab(1);
    g_settingsFocused=false;
  };
  auto activateLibraryHeader=[&](int item){
    if(item<libraryTabCount()) changeLibraryTab(item);
    else openLibrarySettings();
    g_settingsFocused=false;
  };
  auto pageLibrary=[&](int direction){
    const GLay layout=gridLayout();
    const int count=(int)g_visibleGames.size();
    if(g_libraryView==LibraryView::Recent) sel=gridPage(sel,direction,RECENT_PAGE,1,count);
    else sel=gridPage(sel,direction,layout.cols,layout.rows,count);
    keepLibrarySelection=true;
    g_settingsFocused=false;
  };
  const PageScope libraryPage([&]{
    const GLay layout=gridLayout();
    drawLibrary(sel,sel/(layout.cols*layout.rows)*layout.rows);
  });
libraryLoop:
  while(running&&beginUiFrame()){
    if(g_libraryScan){
      std::string selectedKey;
      if(keepLibrarySelection) if(Game *selected=visibleGame(sel)) selectedKey=selected->key;
      pumpGameScan();
      sel=selectedKey.empty()&&!keepLibrarySelection?lastPlayedIndex():visibleIndexForKey(selectedKey);
    }
    {
      // Shares connected after the library was scanned (Manage SMB shares): their game folders are scanned again.
      const auto mountRun=g_smbAutoMount;
      const auto mountedRoots=pumpAutoMountShares();
      if(mountRun&&mountRun!=g_scannedAutoMount.lock()&&
         std::any_of(gamePaths.begin(),gamePaths.end(),[&](const std::string &path){
           return std::any_of(mountedRoots.begin(),mountedRoots.end(),[&](const std::string &root){ return pathAtOrBelow(path,root); });
         })){
        scanGames(gamePaths);
        sel=top=0;
        keepLibrarySelection=false;
      }
    }
#ifndef __SWITCH2__
    if(shortcutPending){
      const PageScope bootWait(drawShortcutBootWait);
      if(Game *game=findGameByKey(shortcutKey)){
        shortcutPending=false;
        selectGame(*game);
        break;
      }
      if(!g_libraryScan){
        // (a USB drive can take longer to mount than the scan waits)
        if(usbSourceMissing(gamePaths)&&!SDL_TICKS_PASSED(SDL_GetTicks(),shortcutDeadline))
          scanGames(shortcutScanOrder(gamePaths,shortcutKey));
        else {
          launcherLog("the shortcut's game is not in the library");
          modalMessageStatic("Game not found",{"The shortcut's game is not in the current library.","",
                                               "Reconnect its storage or update the game folders."});
          break;
        }
      }
      SDL_Event event;
      while(!userExit&&pollUiEvent(event)){
        pumpStick(event);
        if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL)
          userExit=confirmBox(tr("Exit ARMSX2-nx?"),
                              {tr("Active scans and network operations will be cancelled safely."),
                               tr("Return to the HOME Menu?")});
      }
      if(userExit) break;
      renderShortcutBootWait();
      waitForNextFrame(true);
      continue;
    }
#endif
    SDL_Event event; navRepeat();
    while(running&&pollUiEvent(event)){
      pumpStick(event);
      const GLay layout=gridLayout();
      const int cols=layout.cols;
      rows=layout.rows;
      const int count=(int)g_visibleGames.size();
      sel=count?std::clamp(sel,0,count-1):0;
      top=count?(sel/(cols*rows))*rows:0;
      if(event.type==SDL_CONTROLLERAXISMOTION&&
         (event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT||event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT)){
        const size_t trigger=event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT?0:1;
        const bool pressed=event.caxis.value>18000;
        if(pressed&&!g_libraryTriggers[trigger]) pageLibrary(trigger?1:-1);
        g_libraryTriggers[trigger]=pressed;
        continue;
      }
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SWIPE_L||touch==TOUCH_SWIPE_R){
        const int direction=touch==TOUCH_SWIPE_L?1:-1;
        if(g_touch.y0<88) changeLibraryTab((libraryTabIndex()+direction+libraryTabCount())%libraryTabCount());
        else pageLibrary(direction);
        continue;
      }
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
        const int step=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
        if(count) sel=std::clamp(sel+step*(g_libraryView==LibraryView::Recent?1:cols),0,count-1);
        g_settingsFocused=false; keepLibrarySelection=true;
        continue;
      }
      if(touch==TOUCH_TAP){
        keepLibrarySelection=true;
        const int header=libraryHeaderHit(tx,ty);
        if(header>=0){ activateLibraryHeader(header); continue; }
        if(!count&&ui::Contains(libraryEmptyActionRect(),(float)tx,(float)ty)){ activateLibraryEmpty(); continue; }
        const int hit=gridHitTest(tx,ty,top,sel);
        if(hit>=0){
          if(hit==sel&&!g_settingsFocused) selectGame(*visibleGame(sel));
          else sel=hit;
          g_settingsFocused=false;
        }
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      keepLibrarySelection=true;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: {
          const int direction=event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT?-1:1;
          if(g_settingsFocused||!count) break;
          if(g_libraryView==LibraryView::Recent) sel=recentMove(sel,direction);
          else sel=gridNav(sel,direction,0,cols,rows,count);
          break;
        }
        case SDL_CONTROLLER_BUTTON_DPAD_UP: {
          const int previous=sel;
          if(count&&g_libraryView==LibraryView::Recent) sel=recentMove(sel,-2);
          else if(count) sel=gridNav(sel,0,-1,cols,rows,count);
          if(sel==previous) g_settingsFocused=true;
          break;
        }
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
          if(g_settingsFocused) g_settingsFocused=false;
          else if(count&&g_libraryView==LibraryView::Recent) sel=recentMove(sel,2);
          else sel=gridNav(sel,0,1,cols,rows,count);
          break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
          changeLibraryTab((libraryTabIndex()+libraryTabCount()-1)%libraryTabCount());
          break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          changeLibraryTab((libraryTabIndex()+1)%libraryTabCount());
          break;
        case BTN_CONFIRM:
          if(g_settingsFocused) openLibrarySettings();
          else if(count) selectGame(*visibleGame(sel));
          else activateLibraryEmpty();
          break;
        case SDL_CONTROLLER_BUTTON_START: openLibrarySettings(); g_settingsFocused=false; break;
        case BTN_Y:
          if(!g_settingsFocused) if(Game *game=visibleGame(sel)){
            const std::string selectedKey=game->key;
            const int result=perGameMenu(*game);
            if(result==1) selectGame(*game);
            else if(result==2){ scanGames(gamePaths); sel=top=0; keepLibrarySelection=false; }
            else { sortLibraryGames(); sel=visibleIndexForKey(selectedKey); }
            beginScreenFx();
          }
          break;
#ifdef __SWITCH2__
        case SDL_CONTROLLER_BUTTON_BACK:
          if(!g_settingsFocused) if(Game *game=visibleGame(sel)) requestGameShare(*game);
          break;
#endif
        case BTN_CANCEL:
          if(g_settingsFocused) g_settingsFocused=false;
          else if(confirmBox(tr("Exit ARMSX2-nx?"),
                              {tr("Active scans and network operations will be cancelled safely."),
                               tr(startedFromForwarder()?"Return to the HOME Menu?":"Return to the Homebrew Menu?")})){
            userExit=true; running=false;
          }
          break;
      }
    }
    const GLay layout=gridLayout();
    const int count=(int)g_visibleGames.size();
    sel=count?std::clamp(sel,0,count-1):0;
    top=count?(sel/(layout.cols*layout.rows))*layout.rows:0;
    pollUpdateNotification();
    renderGrid(sel,top);
    waitForNextFrame(g_libraryScan!=nullptr);
  }
  if(userExit&&g_ren){
    drawStatus(tr("Closing ARMSX2-nx..."),tr("Finishing background operations safely."));
    SDL_RenderPresent(g_ren);
  }
  g_active=&g_global;
  if(launch) commitAll();
  storeSave(g_global,LAUNCHER_INI);
  storeSave(g_recent,RECENT_INI);

  bool willChain=false;
  std::string emulatorNro;
  if(launch&&envHasNextLoad())
    willChain=prepareLaunch(launchKey,launchPathKey,launchLegacyKey,launchLegacyUnique,launchPath,emulatorNro);
  else if(launch)
    modalMessageStatic("Launch failed",{"This loader cannot start another program: open ARMSX2-nx from the Homebrew Menu."});
  if(launch&&!willChain){
    // Back to the library: the message above said why the game could not start.
    setLauncherCpuBoost(false);
    launch=false;
    running=true;
#ifdef __SWITCH2__
    g_gameShareRequested=false;
#endif
    goto libraryLoop;
  }

  cleanupLauncher();
  if(willChain){
    launcherLog("chainloading %s",emulatorNro.c_str());
    envSetNextLoad(emulatorNro.c_str(),emulatorNro.c_str());
  } else launcherLog(userExit?"exit":"no launch");
  closeLauncherLog();
  return 0;
}
