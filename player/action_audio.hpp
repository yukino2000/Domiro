// SPDX-License-Identifier: MIT
#pragma once
#include "camera.hpp"
#include "../js-host/behavior_digest.hpp"
#include <windows.h>
#include <xaudio2.h>
#include <mutex>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <vector>

namespace domiro::player {
struct SpatialAudio {
    std::array<double,3> position{};
    double unitSize=1, maxDistance=0, strength=1;
    std::array<float,2> mix(const CameraView::ProjectionRows& listener) const {
        const double x=position[0]-listener[0],y=position[1]-listener[1],z=position[2]-listener[2];
        const double d=std::sqrt(x*x+y*y+z*z);
        double gain=unitSize/std::max(unitSize,d);
        if(maxDistance>0) gain*=std::max(0.,1-d/maxDistance);
        const double side=x*listener[4]+y*listener[5]+z*listener[6];
        const double pan=d>1e-6?std::clamp(side/d,-1.,1.)*strength:0;
        return {float(gain*std::sqrt((1-pan)*.5)),float(gain*std::sqrt((1+pan)*.5))};
    }
};

// Immutable decoded PCM is shared by voices. No file access on the action or render path.
class ActionAudio {
    static void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    struct Wave {
        std::vector<BYTE> bytes;
        WAVEFORMATEX format{};
        XAUDIO2_BUFFER buffer{};
        void read(const std::filesystem::path& dir,const std::string& name,DWORD& budget){
            require(name.size()==74 && name.substr(0,6)=="audio-" && name.substr(70)==".wav" &&
                name.find_first_not_of("0123456789abcdef",6)==70,"invalid audio resource");
            struct File { HANDLE h; ~File(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);} } file{
                CreateFileW((dir/name).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
            BY_HANDLE_FILE_INFORMATION info{};
            require(file.h!=INVALID_HANDLE_VALUE && GetFileType(file.h)==FILE_TYPE_DISK && GetFileInformationByHandle(file.h,&info) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) && !info.nFileSizeHigh &&
                info.nFileSizeLow>=44 && info.nFileSizeLow<=budget,"missing, unsafe or oversized WAV");
            budget-=info.nFileSizeLow;bytes.resize(info.nFileSizeLow);DWORD n=0;
            require(ReadFile(file.h,bytes.data(),info.nFileSizeLow,&n,nullptr) && n==bytes.size(),"audio read failed");
            require(behavior::sha256(bytes.data(),n)==name.substr(6,64),"audio digest mismatch");
            auto tag=[&](DWORD i,const char* s){return std::memcmp(bytes.data()+i,s,4)==0;};
            auto word=[&](DWORD i){DWORD v;std::memcpy(&v,bytes.data()+i,4);return v;};
            require(tag(0,"RIFF") && tag(8,"WAVE") && word(4)==n-8,"invalid WAV header");
            for(DWORD i=12;i<n;){
                require(n-i>=8,"truncated WAV chunk");const auto size=word(i+4);
                require(size<=n-i-8 && size+(size&1)<=n-i-8,"invalid WAV length");
                if(tag(i,"fmt ")){
                    require(!format.wFormatTag && size>=16,"invalid WAV format");
                    std::memcpy(&format,bytes.data()+i+8,16);
                    require(format.wFormatTag==WAVE_FORMAT_PCM && format.wBitsPerSample==16 &&
                        (format.nChannels==1||format.nChannels==2) && format.nBlockAlign==2*format.nChannels &&
                        format.nSamplesPerSec>=8000 && format.nSamplesPerSec<=96000 &&
                        format.nAvgBytesPerSec==format.nSamplesPerSec*format.nBlockAlign,"expected PCM16 mono/stereo WAV (8-96 kHz)");
                }else if(tag(i,"data")){
                    require(!buffer.pAudioData && size,"duplicate or empty WAV data");
                    buffer.pAudioData=bytes.data()+i+8;buffer.AudioBytes=size;buffer.Flags=XAUDIO2_END_OF_STREAM;
                }
                i+=8+size+(size&1);
            }
            require(format.nBlockAlign && buffer.AudioBytes && !(buffer.AudioBytes%format.nBlockAlign),"incomplete PCM frames");
        }
    };
    struct Track {
        std::string action,execution;
        Wave* wave=nullptr;
        std::optional<SpatialAudio> spatial;
        float volume=1;
        bool loop=false;
        IXAudio2SourceVoice* voice=nullptr;
        void stop(){if(voice){voice->DestroyVoice();voice=nullptr;}execution.clear();}
    };
    std::map<std::string,Wave> waves;
    std::vector<Track> tracks;
    std::mutex mutex;
    CameraView::ProjectionRows listener{};
    HMODULE library=nullptr;
    IXAudio2* engine=nullptr;
    IXAudio2MasteringVoice* master=nullptr;
    bool com=false, running=false;
    void matrix(Track& t){
        if(t.spatial && t.voice){auto levels=t.spatial->mix(listener);t.voice->SetOutputMatrix(master,1,2,levels.data());}
    }
public:
    ActionAudio(const std::filesystem::path& dir,const Json& manifest){
        const auto& rows=manifest.at("audio");
        require(rows.is_array() && rows.size() && rows.size()<=16,"invalid audio inventory");
        DWORD budget=32*1024*1024;
        std::set<std::string> ids;
        auto number=[](const Json& v,double lo,double hi){double x=v.get<double>();require(v.is_number()&&x>=lo&&x<=hi,"invalid audio value");return x;};
        for(const auto& row:rows){
            const auto id=row.at("id").get<std::string>();
            require(row.size()==5+row.count("spatial") && !id.empty() && id.size()<=96 && ids.insert(id).second &&
                id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-")==std::string::npos,"invalid audio cue");
            auto& t=tracks.emplace_back();t.action=row.at("action").get<std::string>();
            const auto& tools=manifest.at("tools");
            require(std::any_of(tools.begin(),tools.end(),[&](const auto& r){return r.at("name")==t.action;}),"unknown audio action");
            auto name=row.at("source").get<std::string>();auto [it,added]=waves.try_emplace(name);
            if(added)it->second.read(dir,name,budget);
            t.wave=&it->second;t.loop=row.at("loop").get<bool>();t.volume=float(std::pow(10.,number(row.at("volumeDb"),-80,0)/20));
            if(row.contains("spatial")){
                const auto& s=row.at("spatial");const auto& p=s.at("position");
                require(s.size()==4 && p.is_array() && p.size()==3 && t.wave->format.nChannels==1,"spatial audio requires mono PCM and XYZ");
                auto& a=t.spatial.emplace();for(int i=0;i<3;++i)a.position[i]=number(p[i],-1e8,1e8);
                a.unitSize=number(s.at("unitSize"),.001,1e8);a.maxDistance=number(s.at("maxDistance"),0,1e8);
                a.strength=number(s.at("panningStrength"),0,1);
            }
        }
    }
    bool open(){
        com=SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED));
        library=LoadLibraryExW(L"xaudio2_9.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto create=library?reinterpret_cast<decltype(&XAudio2Create)>(GetProcAddress(library,"XAudio2Create")):nullptr;
        if(!create || FAILED(create(&engine,0,XAUDIO2_DEFAULT_PROCESSOR)) || FAILED(engine->CreateMasteringVoice(&master,2)))return false;
        engine->StopEngine();return true;
    }
    ~ActionAudio(){
        for(auto& t:tracks)t.stop();
        if(master)master->DestroyVoice();if(engine)engine->Release();
        if(library)FreeLibrary(library);if(com)CoUninitialize();
    }
    void view(const Camera* camera){
        const auto next=CameraView(camera?*camera:Camera{},{1,1}).projection_rows();
        if(next==listener)return; // Only the UI thread writes this snapshot.
        std::lock_guard<std::mutex> lock(mutex);listener=next;
        for(auto& t:tracks)matrix(t);
    }
    void phase(std::string_view type,const Json& data){
        if(type.substr(0,7)!="action.")return;
        const auto& action=data.at("action").get_ref<const std::string&>();
        const auto& id=data.at("executionId").get_ref<const std::string&>();
        std::lock_guard<std::mutex> lock(mutex);
        bool active=false;
        for(auto& t:tracks){
            if(t.action==action){
                if(type=="action.started"){
                    t.stop();auto buffer=t.wave->buffer;
                    if(t.loop)buffer.LoopCount=XAUDIO2_LOOP_INFINITE;
                    if(SUCCEEDED(engine->CreateSourceVoice(&t.voice,&t.wave->format))){
                        matrix(t);t.voice->SetVolume(t.volume);
                        if(SUCCEEDED(t.voice->SubmitSourceBuffer(&buffer)) && SUCCEEDED(t.voice->Start()))t.execution=id;
                        else t.stop();
                    }
                    if(!t.voice)std::cerr<<"domiro-player: audio voice unavailable\n";
                }else if(t.execution==id)t.stop();
            }
            active|=t.voice!=nullptr;
        }
        if(active&&!running)running=SUCCEEDED(engine->StartEngine());
        if(!active&&running){engine->StopEngine();running=false;}
    }
};
}
