#include "Host.h"
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <map>
#include <string>

namespace {
constexpr u32 absent=0x80010006, badFD=0x8001002a, readOnly=0x80010026,
              invalid=0x80010002, ioError=0x8001002b;
std::map<std::string,int> roots;
std::map<u32,int> files;
std::map<u32,DIR*> directories;
u32 nextFD=3;

std::string guestPath(u32 address) {
    std::string path;
    for (unsigned i=0;i<1024;++i) {
        char c=*guest(address+i,1);
        if (!c) return path;
        path+=c;
    }
    return {};
}

// Walk from an already opened mount. Do not follow symbolic links or
// accept parent components, including in the final position.
int resolve(const std::string& path) {
    for (auto& [prefix,root]:roots) {
        if (path!=prefix && !path.starts_with(prefix+"/")) continue;
        int fd=dup(root);
        for (size_t at=prefix.size(); fd>=0 && at<path.size();) {
            size_t end=path.find('/',at+1);
            auto component=path.substr(at+1,end-at-1);
            at=end;
            if (component.empty() || component==".") continue;
            if (component==".." || component.find_first_of(":\\")!=std::string::npos) {
                close(fd);
                return -1;
            }
            int next=openat(fd,component.c_str(),O_NOFOLLOW|O_RDONLY|O_NONBLOCK|O_CLOEXEC);
            close(fd);
            fd=next;
        }
        return fd;
    }
    return -1;
}
u32 statFile(int fd,u32 address) {
    struct stat s{};
    if (fstat(fd,&s)) return ioError;
    bool dir=S_ISDIR(s.st_mode);
    u8* p=guest(address,52);
    st32(p,(dir ? 0040000 : 0100000)|0555);
    st32(p+4,0); st32(p+8,0);
    st64(p+12,s.st_atime); st64(p+20,s.st_mtime); st64(p+28,s.st_birthtimespec.tv_sec);
    st64(p+36,dir ? 4096 : s.st_size); st64(p+44,4096);
    return 0;
}
}
void mountContent(const char* disc,const char* update) {
    setDiscRoot(disc);
    roots["/dev_bdvd"]=open(disc,O_RDONLY|O_DIRECTORY);
    const bool hasUpdate = update[0] != '\0';
    if (hasUpdate) roots["/dev_hdd0/game/BCES00081"]=open(update,O_RDONLY|O_DIRECTORY);
    roots["/app_home"]=resolve("/dev_bdvd/PS3_GAME/USRDIR");
    for (auto& [prefix,fd]:roots) if (fd<0) stop("content mount failed");
    auto verifyArchive = [](const char* path) {
        int fd=resolve(path);
        char magic[4];
        if (fd<0 || read(fd,magic,4)!=4 || memcmp(magic,"PSAR",4)) stop("archive header");
        close(fd);
        fprintf(stderr,"MOUNT verified %s (read only)\n",path);
    };
    verifyArchive("/app_home/data_ps3.psarc");
    if (hasUpdate) verifyArchive("/dev_hdd0/game/BCES00081/USRDIR/added_data_ps3.psarc");
}
u32 mountCache(PPUContext& c) {
    constexpr u32 invalidCache=0x8002bc01, denied=0x8002bc02;
    if (!u32(c.r[3])) return invalidCache;
    auto* config=guest(c.r[3],1087);
    std::string name(reinterpret_cast<const char*>(config),strnlen((const char*)config,32));
    for (unsigned char ch:name)
        if (!((ch>='a' && ch<='z') || (ch>='A' && ch<='Z') ||
              (ch>='0' && ch<='9') || ch=='_' || ch=='-')) return invalidCache;
    if (name.empty()) name="cache";
    if (!roots.contains("/dev_hdd1")) {
        // The launcher provides a new private working directory per run.
        if (mkdir("dev_hdd1",0700) && errno!=EEXIST) return denied;
        int fd=open("dev_hdd1",O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
        if (fd<0) return denied;
        roots.emplace("/dev_hdd1",fd);
    }
    int fd=roots.at("/dev_hdd1");
    bool fresh=mkdirat(fd,name.c_str(),0700)==0;
    if (!fresh && errno!=EEXIST) return denied;
    int directory=openat(fd,name.c_str(),O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (directory<0) return denied;
    close(directory);
    snprintf(reinterpret_cast<char*>(config)+32,1055,"/dev_hdd1/%s",name.c_str());
    fprintf(stderr,"CACHE %s (%s)\n",name.c_str(),fresh ? "new" : "existing");
    return fresh ? 0 : 1;
}
u32 fileCall(PPUContext& c,u32 op) {
    u32 a=c.r[3], b=c.r[4];
    if (op==811) {
        auto path=guestPath(a);
        fprintf(stderr,"FS mkdir %.1024s\n",path.c_str());
        if (!path.starts_with("/dev_hdd1/")) return readOnly;
        while (path.back()=='/') path.pop_back();
        auto separator=path.rfind('/');
        if (separator==0) return invalid;
        auto name=path.substr(separator+1);
        if (name=="." || name==".." || name.find_first_of(":\\")!=std::string::npos)
            return invalid;
        int parent=resolve(path.substr(0,separator));
        if (parent<0) return absent;
        u32 code=0;
        if (mkdirat(parent,name.c_str(),0700))
            code=errno==EEXIST ? 0x80010014 : ioError;
        close(parent);
        return code;
    }
    if (op==805) {
        const auto path=guestPath(a);
        const int fd=resolve(path);
        if (fd<0) return absent;
        auto* directory=fdopendir(fd);
        if (!directory) {
            close(fd);
            return 0x8001002e; // CELL_ENOTDIR
        }
        st32(guest(b,4),nextFD);
        directories.emplace(nextFD++,directory);
        fprintf(stderr,"FS opendir %.1024s\n",path.c_str());
        return 0;
    }
    if (op==806 || op==807) {
        auto slot=directories.find(a);
        if (slot==directories.end()) return badFD;
        if (op==807) {
            const int error=closedir(slot->second);
            directories.erase(slot);
            return error ? ioError : 0;
        }
        errno=0;
        auto* entry=readdir(slot->second);
        auto* count=guest(c.r[5],8);
        if (!entry) {
            const bool error=errno!=0;
            st64(count,0);
            return error ? ioError : 0;
        }
        constexpr u32 direntBytes=258;
        const auto length=strnlen(entry->d_name,255);
        auto* output=guest(b,direntBytes);
        memset(output,0,direntBytes);
        output[0]=entry->d_type==DT_DIR ? 1 : entry->d_type==DT_LNK ? 3 : 2;
        output[1]=static_cast<u8>(length);
        memcpy(output+2,entry->d_name,length);
        st64(count,direntBytes);
        return 0;
    }
    if (op==801 || op==808) {
        auto path=guestPath(a);
        if (op==801 && (b&01103)) return readOnly;
        int fd=resolve(path);
        fprintf(stderr,"FS %s %.1024s %s\n",op==801 ? "open":"stat",path.c_str(),fd<0 ? "missing":"found");
        if (fd<0) return absent;
        if (op==808) { auto err=statFile(fd,b); close(fd); return err; }
        struct stat s{};
        if (fstat(fd,&s) || !S_ISREG(s.st_mode)) { close(fd); return 0x80010012; }
        files[nextFD]=fd;
        st32(guest(c.r[5],4),nextFD++);
        return 0;
    }
    if (!files.count(a)) return badFD;
    int fd=files.at(a);
    if (op==804) {
        files.erase(a);
        return close(fd) ? ioError : 0;
    }
    if (op==818) {
        if (c.r[5]>2) return invalid;
        auto at=lseek(fd,(s64)c.r[4],c.r[5]);
        if (at<0) return invalid;
        st64(guest(c.r[6],8),at);
        return 0;
    }
    if (op==802) {
        if (c.r[5]>UINT32_MAX) return invalid;
        u32 size=c.r[5], done=0;
        u8* dest=size ? guest(b,size) : nullptr;
        while (done<size) {
            ssize_t n=read(fd,dest+done,std::min(size-done,1u<<20));
            if (n<0 && errno==EINTR) continue;
            if (n<0) return ioError;
            if (!n) break;
            done+=n;
        }
        if (c.r[6]) st64(guest(c.r[6],8),done);
        return 0;
    }
    if (op==809) return statFile(fd,b);
    stop("unsupported file operation");
}

#include <vector>
#include "Metadata.inc"
u32 gameParam(PPUContext& c,bool integer) {
    u32 id=c.r[3];
    const char* key=nullptr;
    if (integer) {
        if (id==102) key="PARENTAL_LEVEL";
        if (id==103) key="RESOLUTION";
        if (id==104) key="SOUND_FORMAT";
    } else {
        if (id<=20) key="TITLE";
        if (id==100) key="TITLE_ID";
        if (id==101) key="VERSION";
        if (id==105) key="PS3_SYSTEM_VER";
        if (id==106) key="APP_VER";
        if (!c.r[5] || c.r[5]>0x10000) return 0x8002cb07;
    }
    if (!key || !c.r[4]) return 0x8002cb07;
    for (auto path:{"/dev_hdd0/game/BCES00081/PARAM.SFO","/dev_bdvd/PS3_GAME/PARAM.SFO"}) {
        int fd=resolve(path);
        if (fd<0) continue;
        std::vector<u8> data(65536), value;
        auto n=read(fd,data.data(),data.size());
        close(fd);
        if (n<=0) continue;
        data.resize(n);
        if (!sfo_parse(data,key,value)) continue;
        if (integer) {
            if (value.size()<4) return 0x8002cb04;
            u32 v;
            memcpy(&v,value.data(),4);
            st32(guest(c.r[4],4),v);
        } else {
            value.push_back(0);
            snprintf((char*)guest(c.r[4],c.r[5]),c.r[5],"%s",(const char*)value.data());
        }
        fprintf(stderr,"PARAM %s read from %s\n",key,path);
        return 0;
    }
    return 0x8002cb04;
}
