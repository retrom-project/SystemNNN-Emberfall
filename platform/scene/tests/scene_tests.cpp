#include "emberfall/scene.hpp"
#include "emberfall/game_session.hpp"
#include "emberfall/story_compositor.hpp"
#include "emberfall/area_assignment.hpp"
#include "nnn/player_behavior.hpp"
#include "nnn/snapshot.hpp"
#include "fixtures/generated_cases.hpp"
#include "../src/chart_node_save.hpp"
#include "../src/legacy_chart.hpp"
#include "../src/game_assets.hpp"
#include "../src/pc_save.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using Byte=std::uint8_t;
using Word=std::uint32_t;
using Bytes=std::vector<Byte>;
namespace scene=emberfall::scene;
constexpr Word control=0x66660002U,system_function=0x66660007U,command=0x66660006U;
constexpr Word draw=0x22220004U,load=0x33330015U,preload=0x3333001fU,effect=0x33330013U,rect=0x33330016U;
constexpr Word clear_all=0x33330012U,clear_layer=0x33330014U;
void require(bool condition,const std::string& text){if(!condition)throw std::runtime_error(text);}
const auto fixtures=std::filesystem::path(EMBERFALL_SCENE_FIXTURE_DIR);
Bytes read_file(const std::filesystem::path& path){std::ifstream input(path,std::ios::binary);require(static_cast<bool>(input),"missing fixture "+path.string());return {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()};}
Bytes asset(const char* name){return read_file(fixtures/"assets"/(std::string(name)+".dwq"));}
Word bits(std::int32_t value){return static_cast<Word>(value);}
struct Code{
    std::vector<Word> words,registry;
    Word pc()const{return 32U+static_cast<Word>(words.size());}
    Word add(std::initializer_list<Word> values){Word start=pc();words.insert(words.end(),values);return start;}
    Word number(Word code,const std::vector<Word>& values){Word start=pc();words.insert(words.end(),{4U+static_cast<Word>(values.size()),code==draw||code==0x22220005U?command:system_function,code,static_cast<Word>(values.size())});words.insert(words.end(),values.begin(),values.end());return start;}
    Word image(Word layer,Word index=1,Word code=load){return add({5,system_function,code,layer,index});}
    Word story(Word index=0){return add({5,system_function,0x33330051U,1,index});}
    Word voice(Word index=4){return number(nnn::audio::voice,{index,0});}
    Word user(Word id,const std::vector<int>& values={}){
        const Word start=pc();
        words.insert(words.end(),{4U+static_cast<Word>(values.size()),0x66660003U,id,static_cast<Word>(values.size())});
        for (int value:values) words.push_back(0x90000000U|(static_cast<Word>(value)&0xffffU));
        return start;
    }
    Word print(Word serial,Word index=0){return add({6,command,0x22220001U,index,serial,0});}
    Word end(){return add({3,control,0x55560005U});}
    Word present(Word value=1){return number(draw,{value});}
    Word place(Word layer,std::int32_t x,std::int32_t y,Word width,Word height){return number(rect,{layer,bits(x),bits(y),width,height,bits(x),bits(y),width,height});}
};
struct Model{
    Code code;
    std::vector<std::string> strings{"story","red","green","alpha","aa_voice"};
    std::vector<Word> command_adjust;
    std::vector<Word> selection_adjust;
    bool message=false;
    std::string message_text="M";
    std::vector<std::string> extra_messages;
};
Bytes script(const Model& model){
    std::vector<Word> words(32,0);words[0]=32;words[1]=0x66660001U;words[2]=0x55550001U;
    words[12]=0x48545053U;words[13]=0x45444145U;words[14]=0x20203052U;words[15]=0x00202020U;
    words.insert(words.end(),model.code.words.begin(),model.code.words.end());
    const auto table=[&](Word kind,Word field,const std::vector<Word>& payload,bool record=false){words[field]=static_cast<Word>(words.size())+(record?0U:4U);words.insert(words.end(),{4U+static_cast<Word>(payload.size()),0x66660001U,0x55550002U,kind});words.insert(words.end(),payload.begin(),payload.end());};
    table(0x44440003U,9,{});table(0x44440003U,16,{},true);table(0x44440003U,17,{},true);
    std::vector<std::string> message_list=model.extra_messages;
    if(message_list.empty() && model.message) message_list.push_back(model.message_text);
    if(!message_list.empty()){
        words[4]=static_cast<Word>(message_list.size());
        std::vector<Word> message(message_list.size(),0);
        const Word base=static_cast<Word>(words.size())+4U;
        for (std::size_t m=0;m<message_list.size();++m) {
            message[m]=base+static_cast<Word>(message.size());
            const auto& item=message_list[m];
            const std::size_t start=message.size();
            message.resize(start+(item.size()+4U)/4U,0);
            for (std::size_t i=0;i<item.size();++i)
                message[start+i/4U]|=static_cast<Word>(static_cast<unsigned char>(item[i]))<<(8U*(i%4U));
        }
        table(0x44440002U,5,message);
    }
    else table(0x44440002U,5,{});
    std::vector<Word> strings(model.strings.size(),0);const Word begin=static_cast<Word>(words.size())+4U;
    for(std::size_t i=0;i<model.strings.size();++i){
        strings[i]=begin+static_cast<Word>(strings.size());Bytes bytes;
        for(char value:model.strings[i])bytes.push_back(static_cast<Byte>(static_cast<unsigned char>(value)));
        bytes.push_back(0);while(bytes.size()%4U)bytes.push_back(0);
        for(std::size_t b=0;b<bytes.size();b+=4U)strings.push_back(Word{bytes[b]}|(Word{bytes[b+1U]}<<8U)|(Word{bytes[b+2U]}<<16U)|(Word{bytes[b+3U]}<<24U));
    }
    words[6]=static_cast<Word>(model.strings.size());table(0x44440001U,7,strings);table(0x44440004U,18,{});table(0x44440005U,20,model.code.registry);
    table(0x44440006U,21,model.selection_adjust);table(0x44440007U,22,model.command_adjust);table(0x44440008U,23,{});
    Bytes bytes;for(Word word:words){word^=UINT32_MAX;for(unsigned shift=0;shift<32;shift+=8)bytes.push_back(static_cast<Byte>((word>>shift)&255U));}return bytes;
}
struct Resources{
    std::map<std::string,Bytes> files{{"red",asset("tiny_red")},{"green",asset("tiny_green")},{"alpha",asset("tiny_alpha")}};
    std::vector<std::string> keys;
    bool read(const std::string& key,Bytes& output){keys.push_back(key);auto found=files.find(key);if(found==files.end())return false;output=found->second;return true;}
    scene::Reader reader(){return [this](const std::string& key,Bytes& output){return read(key,output);};}
};
scene::FrameResult run(const Model& model,Resources& resources,Word width=1,Word height=1){return scene::first_frame(script(model),resources.reader(),width,height);}
void success(const scene::FrameResult& result,Word width,Word height,const Bytes& rgb){require(result.error.empty(),"scene failure: "+result.error);require(result.surface.width==width&&result.surface.height==height&&result.surface.rgb==rgb,"scene RGB/dimensions mismatch");require(result.exec_calls==1,"first-frame path must use one Exec");}
void failure(const scene::FrameResult& result){require(!result.error.empty(),"failure was acknowledged as success");require(result.surface.width==0&&result.surface.height==0&&result.surface.rgb.empty(),"failure exposed partial/stale pixels");}
Model single(Word index=1){Model m;m.code.image(4,index);m.code.number(effect,{4,0});m.code.present();m.code.end();return m;}
void le32(Bytes& bytes,std::size_t offset,Word value){for(unsigned n=0;n<4;++n)bytes[offset+n]=static_cast<Byte>(value>>(8U*n));}
void extension_writer(Bytes& bytes,unsigned base) {
    constexpr std::size_t table=0x178,at=0x600,callee=0x800;
    bytes.resize(0xa00);
    le32(bytes,0x80+4,0x0003014c); // Add an independent executable section.
    le32(bytes,table+80+12,0x3000);le32(bytes,table+80+16,0x400);
    le32(bytes,table+80+20,at);le32(bytes,table+80+36,0x60000020);
    std::copy_n("EXT%d",6,bytes.begin()+0x5f0);
    Bytes writer{0x8b,0x55,8,0x83,0xc2,1,0x52,0x68,0xf0,0x21,0x40,0,
        0x8d,0x45,0xd8,0x50,0xff,0x15,0,0,0,0,0x83,0xc4,12,
        0x8d,0x4d,0xd8,0x51,0x8b,0x55,8,0x83,0xc2,static_cast<Byte>(base),0x52,0x8b,0x45,0xd4,0x50,
        0x8b,0x4d,0xd0,0x8b,0x91,0x60,0x1c,0,0,0x52,0x8b,0x4d,0xd0,0xe8,0,0,0,0};
    le32(writer,54,static_cast<Word>(callee-(at+58)));
    std::copy(writer.begin(),writer.end(),bytes.begin()+at);
    const Bytes header{0x55,0x8b,0xec,0x83,0xec,12,0x89,0x4d,0xf4,0x8b,0x45,8,0x89,0x45,0xf8,
        0x8b,0x4d,0xf8,0x8b,0x55,12,0x89,0x11,0x8b,0x45,0xf8,0x8b,0x4d,16,0x89,0x48,4};
    std::copy(header.begin(),header.end(),bytes.begin()+callee);
}
void extension_size_writer(Bytes& bytes) {
    constexpr Word vtable=0x4020b0,save_slot=16;
    const auto address=[](std::size_t offset) {return static_cast<Word>(0x403000+offset-0x600);};
    const auto put=[&](std::size_t offset,const Bytes& code) {
        std::copy(code.begin(),code.end(),bytes.begin()+static_cast<std::ptrdiff_t>(offset));
    };
    const auto call=[&](std::size_t at,std::size_t target) {le32(bytes,at+1,address(target)-address(at+5));};

    put(0x63a,{0x8b,0x45,0xd0,0x8b,0x88,0x60,0x1c,0,0,0x89,0x4d,0xfc,
        0x8b,0x55,0xfc,0x83,0xc2,32,0x89,0x55,0xfc,0x8b,0x45,8,0x50,0x8b,0x4d,0xfc,0x51,
        0x8b,0x55,0xd0,0x8b,0x42,4,0x8b,0x4d,0xd0,0x8b,0x49,4,0x8b,0x10,0x8b,0x82,0,0,0,0,0xff,0xd0});
    le32(bytes,0x63a+45,save_slot);
    le32(bytes,0x4b0+save_slot,address(0x680));
    le32(bytes,0x4b0+save_slot-4,address(0x6b0));
    le32(bytes,0x4b0+save_slot+8,address(0x6e0));
    put(0x850,{0xc7,0,0,0,0,0});le32(bytes,0x852,vtable);

    // Save dispatch and callback wrappers refer to the same private object.
    put(0x680,{0x55,0x8b,0xec,0x83,0xec,16,0x89,0x4d,0xf0,0x8b,0x4d,12,0x51,0x8b,0x55,8,0x52,
        0x8b,0x45,0xf0,0x8b,0x10,0x8b,0x4d,0xf0,0x8b,0x82,0,0,0,0,0xff,0xd0,0x8b,0xe5,0x5d,0xc2,8,0});
    le32(bytes,0x680+27,save_slot+8);
    const Bytes wrapper{0x55,0x8b,0xec,0x83,0xec,8,0x89,0x4d,0xf8,0x8b,0x45,0xf8,0x8b,0x88,0xd4,0,0,0,0x89,0x4d,0xfc};
    put(0x6b0,wrapper);put(0x6e0,wrapper);
    put(0x6b0+21,{0x8b,0x55,8,0x52,0x8b,0x4d,0xfc,0xe8,0,0,0,0,0x8b,0xe5,0x5d,0xc2,4,0});
    put(0x6e0+21,{0x8b,0x55,12,0x52,0x8b,0x45,8,0x50,0x8b,0x4d,0xfc,0xe8,0,0,0,0,0x8b,0xe5,0x5d,0xc2,8,0});
    call(0x6b0+28,0x720);call(0x6e0+32,0x780);
    put(0x780,{0x55,0x8b,0xec,0x83,0xec,12,0x89,0x4d,0xf8,0x8b,0x55,12,0x52,0x8b,0x4d,0xf8,0xe8,0,0,0,0,
        0x50,0x8b,0x45,0xfc,0x50,0x8b,0x4d,8,0x51,0xe8,0,0,0,0,0x83,0xc4,12,0x8b,0xe5,0x5d,0xc2,8,0});
    call(0x780+16,0x720);

    put(0x720,{0x55,0x8b,0xec,0x83,0xec,12,0x89,0x4d,0xf8,0xc7,0x45,0xfc,0,0,0,0,
        0x8b,0x45,8,0x89,0x45,0xf4,0x83,0x7d,0xf4,2,0x77,35,0x8b,0x4d,0xf4,0xff,0x24,0x8d,0,0,0,0,
        0xc7,0x45,0xfc,17,0,0,0,0xeb,16,0xc7,0x45,0xfc,0,0,0,0,0xeb,7,0xc7,0x45,0xfc,52,0,0,0,
        0x8b,0x45,0xfc,0x8b,0xe5,0x5d,0xc2,4,0});
    le32(bytes,0x720+34,address(0x840));
    for (std::size_t i=0;i<3;++i) le32(bytes,0x840+i*4,address(0x720+38+i*9));
}
Bytes executable_save_fixture(Word effect_layers,Word filename_layers,Word message_size=0,Word status_size=0) {
    constexpr std::size_t pe=0x80, optional=pe+24, table=optional+0xe0;
    constexpr std::size_t code=0x200, names=0x400;
    constexpr Word base=0x400000, name_rva=0x2000;
    Bytes bytes(0x600);
    le32(bytes,0,0x5a4d);
    le32(bytes,60,static_cast<Word>(pe));
    le32(bytes,pe,0x4550);
    le32(bytes,pe+4,0x0002014c); // x86, two sections.
    le32(bytes,pe+20,0x000200e0); // Optional header size, executable image flag.
    le32(bytes,optional,0x10b);
    le32(bytes,optional+16,0x1000);
    le32(bytes,optional+28,base);
    le32(bytes,table+12,0x1000);
    le32(bytes,table+16,0x200);
    le32(bytes,table+20,static_cast<Word>(code));
    le32(bytes,table+36,0x60000020);
    le32(bytes,table+40+12,name_rva);
    le32(bytes,table+40+16,0x200);
    le32(bytes,table+40+20,static_cast<Word>(names));
    le32(bytes,table+40+36,0x40000040);
    const auto write=[&](std::size_t at,std::size_t name_offset,std::string_view name,Word type,Word size,bool wide) {
        std::copy(name.begin(),name.end(),bytes.begin()+static_cast<std::ptrdiff_t>(names+name_offset));
        Bytes writer{0xc7,0x02,0,0,0,0,
            0xc7,0x42,4,0,0,0,0,0xc7,0x42,8,0,0,0,0,0xc7,0x42,12,0,0,0,0};
        le32(writer,2,size);
        le32(writer,9,type);
        if (wide) writer.insert(writer.end(),{0xf3,0x0f,0x7e,0x05});
        else writer.push_back(0xa1);
        const auto address=writer.size();
        writer.resize(address+4);
        le32(writer,address,base+name_rva+static_cast<Word>(name_offset));
        if (wide) writer.insert(writer.end(),{0x66,0x0f,0xd6,0x42,16});
        else writer.insert(writer.end(),{0x89,0x42,16});
        std::copy(writer.begin(),writer.end(),bytes.begin()+static_cast<std::ptrdiff_t>(at));
    };
    write(code,0,"EFFECT",5,32+effect_layers*1024,false);
    write(code+64,16,"EFFECTFILENAME",6,32+filename_layers*256,true);
    if (message_size) write(code+128,32,"MESSAGE",7,message_size,false);
    if (status_size) write(code+256,48,"GAMESTATUS",2,status_size,true);
    extension_writer(bytes,100);
    return bytes;
}
void system_save_names(Bytes& image,int version,bool reference=true) {
    const auto index=static_cast<std::size_t>(version-1);
    const auto name_at=0x4c0+index*0x40;
    const auto code_at=0x340+index*0x20;
    const std::string stem=version==1 ? "sysfile" : "sysfile"+std::to_string(version);
    std::copy(stem.begin(),stem.end(),image.begin()+static_cast<std::ptrdiff_t>(name_at));
    image[name_at+32]='t';
    std::copy(stem.begin(),stem.end(),image.begin()+static_cast<std::ptrdiff_t>(name_at+33));
    if (!reference) return;
    const auto address=static_cast<Word>(0x402000+name_at-0x400);
    if (version==1) {
        constexpr std::array<Byte,6> store{{0xc7,0x82,0xcc,0xe4,0,0}};
        std::copy(store.begin(),store.end(),image.begin()+static_cast<std::ptrdiff_t>(code_at));
        std::copy(store.begin(),store.end(),image.begin()+static_cast<std::ptrdiff_t>(code_at+12));
        le32(image,code_at+6,address);
        le32(image,code_at+18,address+32);
    } else {
        image[code_at]=0xba;le32(image,code_at+1,address);
        image[code_at+5]=0xb8;le32(image,code_at+6,address+32);
    }
}
Bytes system_template_fixture(int version) {
    constexpr std::array<Word,16> codes{{0,1,5,6,7,8,9,10,11,12,13,14,15,16,17,18}};
    constexpr std::array<Word,16> sizes{{64,2048,32800,4128,1312,2080,16416,1056,1056,1056,6432,4128,4128,65568,1056,4128}};
    constexpr std::array<std::string_view,16> names{{"FILE INFO","SYSTEM DATA","MES FLAG","SYSTEMVAR","CGFLAG",
        "SCENEFLAG","FILMFLAG","VOICEFLAG","MOVIEFLAG","MUSICFLAG","OKIKAE","ACHIEVEMENT","TERM",
        "CHARAVOICEFLAG","SYSTEMFLAG2","SELECTMESSAGE"}};
    const Word count=version==1 ? 10U : version==2 ? 14U : 16U;
    Bytes bytes;
    for (std::size_t i=0;i<count;++i) {
        const auto offset=bytes.size();
        const auto length=i==3 && version==1 ? 544U : sizes[i];
        bytes.resize(offset+length);
        le32(bytes,offset,length);le32(bytes,offset+4,codes[i]);
        const auto label=bytes.begin()+static_cast<std::ptrdiff_t>(offset+16);
        std::fill_n(label,15,' ');
        std::copy(names[i].begin(),names[i].end(),label);
    }
    le32(bytes,32,count);
    return bytes;
}
void be32(Bytes& bytes,Word value){for(int shift=24;shift>=0;shift-=8)bytes.push_back(static_cast<Byte>(value>>static_cast<unsigned>(shift)));}
Word crc(const Bytes& bytes){Word value=UINT32_MAX;for(Byte byte:bytes){value^=byte;for(int bit=0;bit<8;++bit)value=(value>>1U)^(0xedb88320U&(0U-(value&1U)));}return value^UINT32_MAX;}
Bytes metadata_heavy(){
    Bytes bytes=asset("tiny_red"),chunks;
    for(int i=0;i<2;++i){Bytes body{'t','E','X','t','k',0};body.resize(4U+3U*1024U*1024U,'x');be32(chunks,static_cast<Word>(body.size()-4U));chunks.insert(chunks.end(),body.begin(),body.end());be32(chunks,crc(body));}
    // PNG starts at64; insert after its fixed33-byte signature/IHDR sequence.
    bytes.insert(bytes.begin()+97,chunks.begin(),chunks.end());le32(bytes,32,static_cast<Word>(bytes.size()-64U));return bytes;
}
// A few bytes of authored configuration, without graphics or game resources.
// Each instance owns a newly created directory and removes only that directory.
struct BehaviorConfig {
    std::filesystem::path root;
    BehaviorConfig(){
        const auto base=std::filesystem::canonical(std::filesystem::temp_directory_path());
        const auto stamp=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        for(unsigned attempt=0;attempt<128U;++attempt){
            const auto candidate=base/("systemnnn-player-behavior-"+stamp+"-"+std::to_string(attempt));
            if(std::filesystem::create_directory(candidate)){root=candidate;break;}
        }
        require(!root.empty(),"cannot create private behavior configuration");
        try{
            std::filesystem::create_directory(root/"init");
            const auto write=[&](const char* name,const char* text){
                std::ofstream output(root/"init"/name,std::ios::binary);
                output<<text;output.close();require(static_cast<bool>(output),"cannot write behavior configuration");
            };
            write("printmessage.xtx","customMessageSpeed 1\nmessageSpeed1 20\nmessageSpeed2 37\n"
                "customAutoMessageSpeed 1\nautoMessageSpeed1 113\nautoMessageSpeed2 137\n"
                "noVoiceLastWait 100\nvoiceLastWait 50\n");
            write("config.xtx","volumeNumber 8\nautoSpeedVolumeExistFlag 1\n");
        }catch(...){std::error_code ignored;std::filesystem::remove_all(root,ignored);throw;}
    }
    ~BehaviorConfig(){std::error_code ignored;std::filesystem::remove_all(root,ignored);}
    BehaviorConfig(const BehaviorConfig&)=delete;
    BehaviorConfig& operator=(const BehaviorConfig&)=delete;
};
struct TempGame {
    std::filesystem::path root;
    explicit TempGame(const Model& model) {
        const auto base=std::filesystem::canonical(std::filesystem::temp_directory_path());
        const auto stamp=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        for(unsigned attempt=0;attempt<128U;++attempt){
            const auto candidate=base/("systemnnn-session-"+stamp+"-"+std::to_string(attempt));
            if(std::filesystem::create_directory(candidate)){root=candidate;break;}
        }
        require(!root.empty(),"cannot create private game");
        try { write("spt/sys.spt",script(model)); }
        catch(...) { std::error_code ignored;std::filesystem::remove_all(root,ignored);throw; }
    }
    void write(const std::string& name,const Bytes& bytes) {
        const auto path=root/name;std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path,std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
        out.close();require(static_cast<bool>(out),"cannot write temporary game");
    }
    void text(const std::string& name,const std::string& value) { write(name,Bytes(value.begin(),value.end())); }
    ~TempGame(){std::error_code ignored;std::filesystem::remove_all(root,ignored);}
    TempGame(const TempGame&)=delete;
    TempGame& operator=(const TempGame&)=delete;
};
scene::SessionOptions initialization_options(){scene::SessionOptions options;options.width=1;options.height=1;options.audio.record_events=true;return options;}
scene::SessionOptions test_options(){
    auto options=initialization_options();
    auto layout=std::make_shared<scene::pc::DirectorySaveLayout>();
    layout->system={1,false,scene::pc::SystemSaveSource::GameFiles};
    layout->extension_code_base=100; // Explicit fixture contract; no inferred EXE in VM-only tests.
    options.save_layout=std::move(layout);
    return options;
}
scene::SessionOptions assignment_fixture(TempGame& temp) {
    namespace panel=scene::panel;
    temp.text("init/game.xtx","extSaveDataNumber 6\nframeTime 20\nvarType 0\nslowPattern 1\n");
    temp.text("spt/command.xtx","selectplace,d\nresult,d\nprintdate,d\n");
    std::string names;
    for (unsigned i=0;i<300;++i) names+="var"+std::to_string(i)+',';
    for (const auto& name:panel::assignment_variable_names()) names+=name+',';
    Bytes encoded(names.begin(),names.end());for (auto& byte:encoded) byte^=255U;
    temp.write("spt/var.fxf",encoded);
    // These small original-format fixtures exercise routing and capture, not
    // replacement art or an acceptance rendering of the private game's UI.
    for (const auto& name:panel::assignment_assets()) temp.write("dwq/"+name+".dwq",asset("lower"));
    // HitTest reads each of the action button's three 160-pixel states.
    // A one-row BMP strip supplies those source positions, with a black color key.
    Bytes action(118+480*3,0);std::fill_n(action.begin(),64,' ');std::copy_n("BMP",3,action.begin());
    std::copy_n("PACKTYPE=0",10,action.begin()+48);
    le32(action,32,static_cast<Word>(action.size()-64));le32(action,36,480);le32(action,40,1);
    action[64]='B';action[65]='M';le32(action,66,static_cast<Word>(action.size()-64));
    le32(action,74,54);le32(action,78,40);le32(action,82,480);le32(action,86,1);
    action[90]=1;action[92]=24;le32(action,98,480*3);
    std::fill(action.begin()+121,action.end(),255);temp.write("dwq/sys/ta_action_bt1.dwq",action);
    temp.write("dwq/red.dwq",asset("tiny_red"));
    auto options=test_options();options.width=800;options.height=600;options.frame_ms=20;options.audio.enabled=false;
    auto layout=std::make_shared<scene::pc::DirectorySaveLayout>(*options.save_layout);
    layout->extension_code_base=200; // Capability behavior must not depend on the sample EXE's block base.
    layout->files.layer_records=16;layout->files.message_width=scene::pc::classic_message_width;
    layout->files.registers_okikae=false;layout->extension_sizes.emplace();
    for (const auto size:panel::assignment_block_sizes)
        layout->extension_sizes->push_back({static_cast<int>(size),scene::pc::ExtensionSizeSource::GameFiles});
    options.save_layout=std::move(layout);return options;
}
void assignment_variables(scene::GameSession& game) {
    const auto& names=scene::panel::assignment_variable_names();
    const auto set=[&](std::size_t i,int value){require(game.set_story_variable(names.at(i),value),"missing assignment fixture variable");};
    set(0,1);set(1,50);set(2,1);set(3,25);
    std::size_t at=4;
    for (int place:{1,2,3}) {set(at++,1);set(at++,place);set(at++,0);}
    for (unsigned area=0;area<9;++area) {
        set(at++,1);set(at++,area==1?5:0);
        if (area>=1 && area<=4) set(at++,1);
    }
    for (unsigned person=0;person<8;++person) {set(at++,1);set(at++,30);set(at++,0);}
    require(at==names.size(),"fixture did not populate the complete variable contract");
}
void manually_resolve_fixture_ext(TempGame& temp,const scene::SessionOptions& options,unsigned code=100) {
    bool blocked=false;
    try { scene::GameSession unresolved(temp.root,options); }
    catch (const std::runtime_error& e) { blocked=std::string(e.what()).find("EXT_START_UNRESOLVED")!=std::string::npos; }
    require(blocked,"required EXT with no writer evidence was not blocked");
    const auto config=scene::pc::read_save_layout(temp.root);
    require(config && !config->layout.extension_code_base,"failure was mislabeled as no EXT");
    const auto bytes=read_file(config->file);
    std::string text(bytes.begin(),bytes.end());
    const std::string failed=u8"ext_start_code 解析失败";
    const auto at=text.find(failed);
    require(at!=std::string::npos,"unresolved EXT state was not persisted");
    text.replace(at,failed.size(),"ext_start_code "+std::to_string(code));
    temp.text(config->file.lexically_relative(temp.root).generic_string(),text);
}
Bytes pcm_vaw(unsigned channels,unsigned rate,unsigned bits,const Bytes& pcm) {
    Bytes b(108U+pcm.size(),0);
    const std::string header="PACKTYPE=0";std::copy(header.begin(),header.end(),b.begin()+48);
    const auto tag=[&](std::size_t at,const char* text){std::copy(text,text+4,b.begin()+static_cast<std::ptrdiff_t>(at));};
    const auto le16=[&](std::size_t at,unsigned value){b[at]=static_cast<Byte>(value);b[at+1]=static_cast<Byte>(value>>8U);};
    tag(64,"RIFF");tag(72,"WAVE");tag(76,"fmt ");le32(b,80,16);le16(84,1);le16(86,channels);
    le32(b,88,rate);le16(96,channels*bits/8U);le16(98,bits);tag(100,"data");le32(b,104,static_cast<Word>(pcm.size()));
    std::copy(pcm.begin(),pcm.end(),b.begin()+108);return b;
}
struct Suite{int passed=0,failed=0;void test(const std::string& name,const std::function<void()>& body){try{body();++passed;std::cout<<"PASS "<<name<<'\n';}catch(const std::exception& error){++failed;std::cerr<<"FAIL "<<name<<": "<<error.what()<<'\n';}}};
} // namespace

int main(){
    Suite suite;
    suite.test("Native date card owns presentation and resumes only after the final submitted frame",[]{
        Model model;model.message=true;model.code.image(0,1);model.code.number(effect,{0,0});
        model.code.user(2);model.code.print(1);model.code.end();
        TempGame temp(model);const auto options=assignment_fixture(temp);
        scene::GameSession game(temp.root,options);assignment_variables(game);
        require(game.stats().decodes==0,"Native capability recognition decoded its asset list");
        require(game.step_frame(0).wait==scene::Wait::NativePanel && game.native_panel_mode()==50 &&
            !game.native_panel_can_save() && !game.needs_message_plane() && !game.story_draws_screen_layer(),
            "Date command did not enter its explicit native rendering mode");
        const auto layer_count=game.layers()[0].count;
        const auto native=game.snapshot();require(native[4]==18,"Assignment snapshot did not use its state-bearing version");
        nnn::snapshot::Reader inspect(native);scene::GameSession::inspect_snapshot(inspect);
        game.restore_snapshot(native);
        bool rejected=false;try {(void)game.export_pc_save();} catch (const std::runtime_error&) {rejected=true;}
        require(rejected,"Date card was exposed as a PC save position");
        require(game.step_frame(20*53).wait==scene::Wait::NativePanel && game.native_panel_mode()==50 &&
            game.state().dialogue.sequence==0 && game.layers()[0].count==layer_count,
            "Date callback advanced script/layer state before presentation");
        scene::StoryCompositor compositor;
        require(compositor.present(game,true,true,[](const auto&){return false;})==
                scene::StoryCompositor::PresentOutcome::SubmitFailed && game.state().wait==scene::Wait::NativePanel,
            "Failed native frame submission resumed the suspended script");
        require(compositor.present(game,true,true,[](const auto& image){
                return std::all_of(image.rgb.begin(),image.rgb.end(),[](Byte v){return v==0;});})==
                scene::StoryCompositor::PresentOutcome::Presented && game.state().wait==scene::Wait::Running &&
                game.native_panel_mode()==0,"Final native exit frame was not committed before returning");
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.state().dialogue.message_id==1,
            "Date command did not resume its actual caller");
        std::filesystem::remove(temp.root/"dwq/sys/ta_day_moon10.dwq");
        scene::GameSession missing(temp.root,options);assignment_variables(missing);
        require(missing.step_frame(0).wait==scene::Wait::Dialogue && missing.native_panel_mode()==0,
            "Incomplete original asset contract enabled a private capability");
    });
    suite.test("Native assignment saves real EXT state, queues input and resumes original menus",[]{
        Model model;model.message=true;model.code.image(0,1);model.code.number(effect,{0,0});
        model.code.print(7);
        model.code.user(0);model.code.print(1);model.code.user(1);model.code.print(2);model.code.end();
        TempGame temp(model);auto options=assignment_fixture(temp);options.audio.enabled=true;
        temp.text("spt/bgmlist.xtx","first,First\n");
        temp.write("wgq/first.wgq",read_file(fixtures/"assets/tone_first.wgq"));
        scene::GameSession game(temp.root,options);assignment_variables(game);
        nnn::SystemEvent music;music.opcode=nnn::audio::music;music.parameters={1,-1,-6,0,0};
        require(game.audio().submit(music).empty(),"Negative-repeat map BGM did not start");
        scene::InputState next;next.advance=true;
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"Map retained-message fixture did not reach its preceding PRINT");
        require(game.step_frame(0,next).wait==scene::Wait::NativePanel && game.native_panel_mode()==51 && game.native_panel_can_save(),
            "Assignment command did not enter original mode 51");
        const auto unpresented=scene::GameSession::inspect_pc_save(game.export_presented_pc_save(),64*1024);
        require(!unpresented.pixels.empty() && unpresented.pixels[0]==0xff000000U,
            "Unpresented native screen reused the previous story thumbnail");
        game.step_frame(200);game.after_present();
        const auto original=scene::pc::parse_save(game.export_presented_pc_save());
        require(original.status.game_mode==51 && original.status.bgm_plays==-1 && original.status.bgm_volume==84 &&
            original.extension_code_base==200 && original.extensions.size()==6 &&
            original.extensions[3][0]==1 && original.extensions[4][4]==2 && original.extensions[5][0]==1,
            "PC save did not use configured block base and actual six-block assignment state");
        require(original.status.last_message_id==7 && original.status.message_serial==7 &&
            original.status.message_count==1 && original.messages[0]=="M",
            "Non-selection PC save discarded its retained print buffer");
        require(original.status.large_comments[0].empty() &&
            scene::GameSession::inspect_pc_save(scene::pc::write_save(original),0).summary.empty(),
            "Native panel exposed inactive story text as its current summary");
        require(original.thumbnail.pixels[0]==0x6533c9U,"PC native thumbnail did not use the original panel's submitted pixels");
        game.native_panel_input(485,26,true,false);
        game.native_panel_input(700,500,false,false); // A later hover must not overwrite the click position.
        game.step_frame(0);require(!game.native_panel_can_save(),"Pending native input was incorrectly called idle");
        game.step_frame(20);require(!game.native_panel_can_save() && !game.request_native_panel_menu(13),
            "Queued click was lost or system menu opened while moving a character");
        bool rejected=false;try {(void)game.export_pc_save();} catch (const std::runtime_error&) {rejected=true;}
        require(rejected,"Mid-selection assignment exported a PC save");
        const auto dragging=game.snapshot();game.restore_snapshot(dragging);
        require(!game.native_panel_can_save(),"Native snapshot lost the in-progress character assignment");
        game.native_panel_input(700,500,false,true);game.step_frame(20);
        require(game.native_panel_can_save(),"Right click did not cancel only the active drag");
        game.native_panel_input(485,26,true,false);game.step_frame(20);
        game.native_panel_input(150,163,true,false);game.step_frame(20);
        require(game.native_panel_can_save(),"Dropping on the original area did not finish character selection");
        const auto assigned=scene::pc::parse_save(game.export_pc_save());
        require(assigned.extensions[4][0]==3 && game.named_variable(std::string(scene::panel::assignment_destination_name(0)),false,-1)==0,
            "Destination was not retained privately until action confirmation");
        require(game.request_native_panel_menu(13),"Idle assignment refused its original system menu");
        game.step_frame(260);game.after_present();
        require(game.take_native_panel_menu()==13 && game.take_native_panel_menu()==0 && game.native_panel_can_save(),
            "Native system menu request was lost, repeated or made the suspended map unsavable");
        const auto paused=game.snapshot();game.step_frame(2000);
        require(game.snapshot()==paused,"Suspended map consumed animation time behind a system menu");
        require(game.resume_native_panel() && game.native_panel_can_save() &&
            scene::pc::parse_save(game.export_pc_save()).extensions==assigned.extensions,
            "Menu return replaced the existing destinations or entry baseline");
        const auto pending_preview=scene::GameSession::inspect_pc_save(game.export_presented_pc_save(),64*1024);
        require(!pending_preview.pixels.empty() && pending_preview.pixels[0]==0xff000000U,
            "Menu return reused a native thumbnail before the resumed frame was submitted");
        game.restore_snapshot(paused);
        require(game.native_panel_mode()==51 && game.native_panel_can_save() && game.take_native_panel_menu()==0 &&
            !game.resume_native_panel(),"Saved menu state restored a frozen or duplicate external menu");
        game.restore_pc_save(scene::pc::write_save(assigned));
        require(game.state().wait==scene::Wait::NativePanel && game.native_panel_mode()==51 &&
            game.audio().pc_state().music_plays==-1 && !game.audio().state().bgm.looping &&
            game.state().dialogue.raw_bytes.empty() && game.state().dialogue.display_bytes.empty() && !game.needs_message_plane() &&
            scene::pc::parse_save(game.export_pc_save()).extensions==assigned.extensions,
            "PC mode51 did not restore all six value blocks and the actual pending command");
        game.native_panel_input(641,470,true,false);game.step_frame(20);game.step_frame(180);
        require(!game.native_panel_can_save() && game.named_variable(std::string(scene::panel::assignment_destination_name(0)),false,-1)==3,
            "Original action did not commit selected destinations before its fade");
        game.step_frame(240);require(game.state().wait==scene::Wait::NativePanel,"Map exited before its final frame was presented");
        game.after_present();require(game.step_frame(0).wait==scene::Wait::Dialogue,"Map action did not resume the caller");
        const auto dialogue_pc=scene::pc::parse_save(game.export_pc_save());
        require(dialogue_pc.status.game_mode==10 && dialogue_pc.extensions[4][0]==3 && dialogue_pc.extensions[5][0]==0,
            "Ordinary dialogue save lost its previous private extension state");
        const auto dialogue_native=game.snapshot();game.restore_snapshot(dialogue_native);
        require(scene::pc::parse_save(game.export_pc_save()).extensions==dialogue_pc.extensions,
            "Ordinary native snapshot lost assignment state between private commands");
        game.restore_pc_save(scene::pc::write_save(dialogue_pc));
        scene::InputState click;click.advance=true;
        require(game.step_frame(0,click).wait==scene::Wait::NativePanel && game.native_panel_mode()==52 && !game.native_panel_can_save(),
            "Result command was replaced by a generic modal or skipped after load");
        const auto result=game.snapshot();game.restore_snapshot(result);
        game.step_frame(20*53);game.after_present();
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.state().dialogue.message_id==2,
            "Restored result did not return at the original hold/fade boundary");
    });
    suite.test("Native extension and snapshot candidates reject corruption without changing the live map",[]{
        Model model;model.message=true;model.code.user(0);model.code.print(1);model.code.end();
        TempGame temp(model);const auto options=assignment_fixture(temp);
        scene::GameSession game(temp.root,options);assignment_variables(game);game.step_frame(0);game.after_present();
        const auto saved=scene::pc::parse_save(game.export_pc_save());const auto before=game.snapshot();
        auto broken=saved;broken.extensions[2].pop_back();bool rejected=false;
        try {game.restore_pc_save(scene::pc::write_save(broken));} catch (const std::runtime_error&) {rejected=true;}
        require(rejected && game.snapshot()==before,"Failed six-EXT candidate mutated the original map");
        broken=saved;broken.extensions[4][0]=10;rejected=false;
        try {game.restore_pc_save(scene::pc::write_save(broken));} catch (const std::runtime_error&) {rejected=true;}
        require(rejected && game.snapshot()==before,"Invalid EXT destination was published to a live session");
        Bytes memory;for (const auto& block:saved.extensions) memory.insert(memory.end(),block.begin(),block.end());
        memory.push_back(0);memory.push_back(0); // Native-only resume and suppress-entrance flags.
        auto invalid=before;
        const auto found=std::search(invalid.begin(),invalid.end(),memory.begin(),memory.end());
        require(found!=invalid.end(),"Native snapshot omitted its typed persistent assignment memory");
        invalid[static_cast<std::size_t>(found-invalid.begin())+memory.size()]=3;rejected=false;
        try {game.restore_snapshot(invalid);} catch (const std::runtime_error&) {rejected=true;}
        require(rejected && game.snapshot()==before,"Unknown native panel tag replaced the current session");
        Bytes dimension(12);le32(dimension,0,800);le32(dimension,4,600);le32(dimension,8,800*600*3);
        invalid=before;const auto surface=std::search(invalid.begin(),invalid.end(),dimension.begin(),dimension.end());
        require(surface!=invalid.end(),"Native snapshot omitted its actual presented surface");
        le32(invalid,static_cast<std::size_t>(surface-invalid.begin()),8193);rejected=false;
        try {game.restore_snapshot(invalid);} catch (const std::runtime_error&) {rejected=true;}
        require(rejected && game.snapshot()==before,"Invalid native presentation dimensions escaped candidate validation");
    });
    suite.test("script input waits at the return PC and commits the original name and replacement state",[]{
        Model model;model.message=true;model.message_text="#L/#F, #02/#S03";
        model.code.print(1);model.code.user(0);model.code.print(2);
        model.code.user(1,{2,0});model.code.user(1,{3,1});
        model.code.user(1,{99,2});model.code.user(1,{0,3});
        model.code.print(3);model.code.user(0);model.code.print(4);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\nNameInputIsDefault 1\nKanjiInputIsDefault 1\n"
            "seiInitData Old\nmeiInitData Given\nuseDefaultOkikae 1\nJumpFlag 1\n"
            "compareResultVarName compared\nanswerStringNumber 1\nanswerString1 word\n");
        temp.text("init/nameInput.xtx","meiFlag 0\nmeiFixFlag 1\nmeiFixData Fixed\nnullNameOk 1\nseiMax 3\n"
            "statusVarName result\ntimeVarName elapsed\n");
        temp.text("init/kanjiInput.xtx","kakuteiTextMax1 4\n");
        temp.text("nya/softkey.xtx","kakuteiTextMax 5\n");
        temp.text("nya/okikae.xtx","2,BASE\n");
        temp.text("spt/command.xtx","NAMEINPUT,0\nKANJIINPUT,2\n");
        temp.text("spt/function.xtx","check,2\n");
        const std::string variables="result\nelapsed\ncompared\n";
        Bytes encoded(variables.begin(),variables.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        auto options=test_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        require(options.runtime->set_system_name("Stored","Global"),"initial system names");
        require(options.runtime->set_system_replacement(3,"SYS"),"initial system substitution");
        scene::GameSession game(temp.root,options);
        require(game.step_frame(0).dialogue.display_bytes=="Stored/Global, BASE/SYS","initial text expansion");
        game.capture_backlog_jump(1);
        const auto old_jump=game.backlog().back().jump_id;
        const auto old_native=game.snapshot(),old_pc=game.export_pc_save();
        scene::InputState advance;advance.advance=true;
        const auto name=game.step_frame(0,advance).modal;
        require(name && name->mode==nnn::RuntimeMode::NameInput && !name->return_mode &&
            name->text==std::vector<std::string>{"Stored","Fixed","Old","Given"} && name->byte_limits[0]==6 &&
            game.mode()==static_cast<int>(nnn::RuntimeMode::NameInput),"name request source config");
        const auto word=game.state().word;
        bool rejected=false;
        try { (void)game.snapshot(); } catch (const std::runtime_error&) { rejected=true; }
        require(rejected && game.step_frame(100,advance).word==word &&
            game.state().wait==scene::Wait::Modal,"pending input must not step or save");
        require(!game.complete_modal(name->request+1,true,2,{"","bad"}) &&
            !game.complete_modal(name->request,true,2,{"toolong","bad"}) &&
            game.complete_modal(name->request,true,10000,{"","ignored"}),
            "stale, overlong and blank name completion policy");
        require(game.variable(0)==1 && game.variable(1)==9999 && game.take_system_save_request() &&
            game.step_frame(0).dialogue.display_bytes=="Old/Fixed, BASE/SYS","fixed and empty-default name commit");
        auto pending=game.step_frame(0,advance).modal;
        require(pending && pending->mode==nnn::RuntimeMode::KanjiInput && pending->byte_limits==std::vector<int>{4} &&
            pending->text==std::vector<std::string>{""} && pending->arguments==std::vector<nnn::Value>{2,0},
            "local replacement modal args and capacity");
        require(!game.complete_modal(pending->request,false,0,{}) &&
            !game.complete_modal(pending->request,true,0,{""}) &&
            game.complete_modal(pending->request,true,0,{"word"}),"KANJI requires nonempty confirmation");
        Model menu;menu.code.add({6,0x66660004U,0,2,0x90000002U,0x90000001U}); // check(2,1)
        menu.code.present();menu.code.end();
        temp.write("spt/menu.spt",script(menu));
        auto preview_options=options;preview_options.runtime=game.runtime()->fork();
        auto preview=scene::GameSession::create_ui_preview(temp.root,preview_options);
        preview->reset_ui_background("menu",12,preview_options.runtime);
        require(preview->step_ui_background({},false).wait==scene::Wait::Draw && preview->variable(2)==1 &&
            game.variable(2)==0,"decorative CHECK sees local text and keeps its result private");
        for (const std::string input:{"outer","New","First"}) {
            pending=game.step_frame(0).modal;
            require(pending && pending->byte_limits==std::vector<int>{5} &&
                game.complete_modal(pending->request,true,0,{input}),"KANJI target completion");
        }
        const auto& after=game.step_frame(0).dialogue;
        require(after.display_bytes=="New/First, word/outer" && after.raw_bytes==model.message_text &&
            game.runtime()->system_replacement(3)=="outer","four KANJI targets and original bytes");
        const auto saved=game.snapshot();
        nnn::snapshot::Reader inspected(saved);
        scene::GameSession::inspect_snapshot(inspected,[](const scene::FrameState& state){
            return state.wait==scene::Wait::Dialogue && state.dialogue.display_bytes=="New/First, word/outer";
        });
        const nnn::snapshot::Bytes truncated(saved.begin(),saved.end()-1);
        nnn::snapshot::Reader invalid_inspection(truncated);
        bool inspection_rejected=false;
        try { scene::GameSession::inspect_snapshot(invalid_inspection); }
        catch (const std::runtime_error&) { inspection_rejected=true; }
        require(inspection_rejected,"resource-independent snapshot inspection must reject a truncated payload");
        pending=game.step_frame(0,advance).modal;
        require(pending && game.complete_modal(pending->request,false,27,{}) &&
            game.variable(0)==0 && game.variable(1)==27 &&
            game.step_frame(0).dialogue.display_bytes=="New/First, word/outer","NAME cancel must retain names and return status/time");
        require(game.restore_backlog_jump(old_jump,1) && game.runtime()->runtime_text().surname=="Stored" &&
            game.runtime()->runtime_text().given_name=="Global" && game.runtime()->system_replacement(3)=="outer",
            "Backlog restores both names but leaves the system replacement table live");
        game.restore_snapshot(saved);
        require(game.runtime()->runtime_text().surname=="New" && game.runtime()->runtime_text().given_name=="First" &&
            game.runtime()->system_replacement(3)=="outer","native snapshot name commit");
        rejected=false;
        try { game.restore_snapshot(old_native,[](const scene::FrameState&){return false;}); }
        catch (const std::runtime_error&) { rejected=true; }
        require(rejected && game.runtime()->runtime_text().surname=="New","failed restore changed global names");
        game.restore_pc_save(old_pc);
        require(game.runtime()->runtime_text().surname=="Stored" && game.runtime()->runtime_text().given_name=="Global" &&
            game.state().dialogue.display_bytes=="Stored/Global, BASE/outer","PC slot re-expands original bytes with live system table");
        const auto unavailable=game.step_frame(0,advance).modal;
        require(unavailable && game.abort_modal(unavailable->request,"missing art",31)==0 &&
            game.abort_modal(unavailable->request,"duplicate")==-1 && game.variable(0)==0 && game.variable(1)==31 &&
            game.runtime()->runtime_text().surname=="Stored","unavailable name UI follows cancellation without changing names");
    });
    suite.test("input byte validation accepts complete game pairs and honors command class gates",[]{
        Model model;model.message=true;model.message_text="#\x90\xa9";
        model.code.user(0);model.code.user(1,{0,2});model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","NameInputIsDefault 1\nNameInputClassDisable 1\nKanjiInputIsDefault 1\n");
        temp.text("spt/command.xtx","nameinput\n0\nkanjiinput\n2\n");
        temp.text("init/kanjiInput.xtx","kakuteiTextMax3 1\n");
        scene::GameSession game(temp.root,test_options());
        const auto pending=game.step_frame(0).modal;
        require(pending && pending->mode==nnn::RuntimeMode::KanjiInput && pending->byte_limits==std::vector<int>{2},
            "class-disabled name command must pass, leaving the later kanji request");
        require(!game.complete_modal(pending->request,true,0,{"a"}) &&
            !game.complete_modal(pending->request,true,0,{"\x82"}) &&
            !game.complete_modal(pending->request,true,0,{std::string("\x82\0",2)}) &&
            game.complete_modal(pending->request,true,0,{"\x81\x01"}),
            "accept valid tunneled pairs without accepting incomplete or NUL data");
        const auto& line=game.step_frame(0).dialogue;
        require(line.display_bytes=="\x81\x01" && line.raw_bytes==model.message_text &&
            game.runtime()->runtime_text().surname=="\x81\x01","raw game bytes preserved");
    });
    suite.test("optional class creation and default command registration are independent",[]{
        struct Flags { const char* values; bool created,registered; };
        for (const auto& flags:{
            Flags{"",false,false},
            Flags{"SelectZukanIsDefault 1\n",true,true},
            Flags{"SelectZukanIsDefault 1\nSelectZukanClassDisable 1\n",false,false},
            Flags{"SelectZukanIsDefault 0\nSelectZukanClassDisable 0\n",true,false}}) {
            Model model;model.message=true;
            model.code.add({5,0x66660004U,0,1,0x90000001U}); // zukanon(1)
            model.code.user(0);model.code.print(1);model.code.end();
            TempGame temp(model);
            temp.text("init/game.xtx",flags.values);
            temp.text("init/selectZukan.xtx","appearVarName seen\nfilenameSeat seat\n");
            temp.text("spt/command.xtx","selectzukan,0\n");
            temp.text("spt/function.xtx","zukanon,1\n");
            const std::string variables="seen\n";
            Bytes encoded(variables.begin(),variables.end());
            for (auto& byte:encoded) byte^=0xffU;
            temp.write("spt/var.fxf",encoded);
            scene::GameSession game(temp.root,test_options());
            auto modal=game.step_frame(0).modal;
            require(modal.has_value()==flags.registered && game.variable(0)==(flags.created ? 1 : 0),
                "user command gate or class function dispatch differed");
            if (modal) {
                require(game.abort_modal(modal->request,"test") ==0 && game.step_frame(0).wait==scene::Wait::Dialogue,
                    "script modal cleanup");
            }
            require(game.open_modal(nnn::RuntimeMode::SelectZukan,nnn::RuntimeMode::Omake)==flags.created,
                "external panel must use class creation gate");
        }
    });
    suite.test("both place classes keep independent rules across a native save and decorative preview",[]{
        Model model;model.message=true;model.code.print(7);model.code.user(0);model.code.user(1);model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","SelectPlaceIsDefault 1\nSelectPlace2IsDefault 1\n");
        temp.text("spt/command.xtx","SELECTPLACE,0\nSELECTPLACE2,0\n");
        const std::string variables="first\nsecond\nvisible\nenabled\nchara\nfirstHover\nsecondHover\n";
        Bytes encoded(variables.begin(),variables.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","0\n0\n1\n1\n4\n0\n0\n");
        temp.text("init/selectPlace.xtx","selectedPlaceVarName first\nonButtonVarName firstHover\n");
        temp.text("init/selectPlace2.xtx","placeNumber 3\nselectedPlaceVarName second\nonButtonVarName secondHover\n"
            "placeAppearFlag 1\nplaceAppearVarName2 visible\nplaceAppearVarName3 visible\n"
            "selectFlag 1\nplaceSelectOkVarName3 enabled\ncharaFlag 1\nplaceCharaVarName3 chara\n");
        auto options=test_options();
        scene::GameSession game(temp.root,options);
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"Place retained-message fixture did not reach its preceding PRINT");
        require(game.step_frame(0,advance).wait==scene::Wait::Place && game.place_mode()==nnn::RuntimeMode::SelectPlace &&
            game.places()==std::vector<int>{2} && game.place_characters()==std::vector<int>{0},"first class setup");
        const auto first=game.snapshot();
        const auto first_pc=game.export_pc_save();
        const auto first_slot=scene::pc::parse_save(first_pc);
        require(first_slot.status.message_count==1 && first_slot.status.last_message_id==7 && first_slot.messages[0]=="M",
            "Place PC save discarded its retained print buffer");
        require(first_slot.status.large_comments[0].empty() &&
            scene::GameSession::inspect_pc_save(first_pc,0).summary.empty(),
            "Place exposed inactive story text as its current summary");
        scene::InputState choose;choose.choice=1;
        require(game.step_frame(0,choose).wait==scene::Wait::Place && game.place_mode()==nnn::RuntimeMode::SelectPlace2 &&
            game.places()==std::vector<int>{0,1,2} && game.place_characters()==std::vector<int>{0,0,4} &&
            game.variable(0)==1 && game.variable(1)==0,"second class setup");
        const auto second=game.snapshot();
        const auto second_pc=game.export_pc_save();
        auto preview=scene::GameSession::create_ui_preview(temp.root,options);
        preview->start_ui_background("sys",static_cast<int>(nnn::RuntimeMode::SelectPlace2));
        preview->set_ui_place_preview(3);
        require(preview->named_variable("secondHover")==3 && preview->named_variable("firstHover")==0,
            "mode 35 preview must use its own hover variable");
        require(game.step_frame(0,choose).wait==scene::Wait::Place,"hidden place accepted");
        choose.choice=2;
        require(game.step_frame(0,choose).wait==scene::Wait::Place,"disabled place accepted");
        choose.choice=3;
        require(game.step_frame(0,choose).wait==scene::Wait::Dialogue && game.place_mode()==nnn::RuntimeMode::Nothing &&
            game.variable(1)==3 && game.variable(5)==1 && game.variable(6)==3,"selection result and hover");
        options.runtime=game.runtime()->fork();
        scene::GameSession title(temp.root,options);
        require(title.named_variable("second")==0 && title.named_variable("second",true)==3,
            "external menu checks can read the last committed story locals");
        game.restore_snapshot(first);
        require(game.place_mode()==nnn::RuntimeMode::SelectPlace && game.places()==std::vector<int>{2},
            "first place class snapshot");
        game.restore_snapshot(second);
        require(game.place_mode()==nnn::RuntimeMode::SelectPlace2 && game.places()==std::vector<int>{0,1,2} &&
            game.step_frame(0,choose).wait==scene::Wait::Dialogue && game.variable(1)==3,"second place class snapshot");
        game.restore_pc_save(first_pc);
        require(game.place_mode()==nnn::RuntimeMode::SelectPlace && game.places()==std::vector<int>{2},
            "PC slot restores the first place command");
        game.restore_pc_save(second_pc);
        require(game.place_mode()==nnn::RuntimeMode::SelectPlace2 && game.places()==std::vector<int>{0,1,2} &&
            game.step_frame(0,choose).wait==scene::Wait::Dialogue && game.variable(1)==3,
            "PC slot restores the second place command and its result");
        temp.text("spt/varinitdata.xtx","0\n77\n1\n0\n4\n0\n0\n");
        scene::GameSession empty(temp.root,test_options());
        choose.choice=1;
        require(empty.step_frame(0).wait==scene::Wait::Dialogue && empty.step_frame(0,advance).wait==scene::Wait::Place &&
            empty.step_frame(0,choose).wait==scene::Wait::Dialogue &&
            empty.variable(1)==77,"a place2 panel without legal choices must resume without a fabricated selection");
    });
    suite.test("hint and zukan modal actions stay in the native menu until the original return path",[]{
        Model model;model.message=true;
        model.code.user(0);
        model.code.add({5,0x66660004U,0,1,0x9000001fU}); // zukanon(31)
        model.code.user(1);model.code.user(2,{1});model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","SelectHintIsDefault 1\nSelectZukanIsDefault 1\nPrintHintIsDefault 1\n");
        temp.text("spt/command.xtx","selecthint 0\nselectzukan,0\nprinthint,1\n");
        temp.text("spt/function.xtx","zukanon,1\n");
        const std::string variables="locked\nunlocked\nseenA\nseenB\nchosen\n";
        Bytes encoded(variables.begin(),variables.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","0\n1\n2\n0\n9\n");
        temp.text("init/selectHint.xtx","groupNumber 3\ngroup1Flag locked\ngroup2Flag unlocked\n"
            "group2FileName visible_hint\ngroup3Flag unlocked\n");
        temp.text("init/printHint.xtx","hintAllNumber 3\npicNumX 1\npicNumY 1\nhint3Number 1\nhint3flag1 unlocked\n"
            "hint3filename1 missing_picture\n"
            "hint2Number 3\nhint2flag1 unlocked\nhint2filename1 missing_first\n"
            "hint2flag2 unlocked\nhint2filename2 visible_picture\nnopicFilename locked_picture\n");
        temp.write("sys/visible_picture.dwq",asset("tiny_red"));
        temp.write("sys/locked_picture.dwq",asset("tiny_green"));
        temp.text("init/selectZukan.xtx","zukanNumber 32\nzukanNumberX 8\nzukanNumberY 4\nfilenameSeat seat\n"
            "appearVarName seenA\nappearVarName2 seenB\nreturnVarName chosen\n");
        scene::GameSession game(temp.root,test_options());
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::SelectHint && modal->rows.size()==1 &&
            modal->rows[0].id==2 && modal->rows[0].asset=="visible_hint","locked or unavailable hint groups must stay hidden");
        const auto start_id=modal->request;
        require(game.act_modal(start_id,1,1)==-1 && game.act_modal(start_id,1,3)==-1 &&
            game.act_modal(start_id,1,2)==1 &&
            game.act_modal(start_id,0,0)==-1,"only a current, unlocked group can open");
        modal=game.state().modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintHint && modal->group==2 && modal->pages==3 && modal->page==1 &&
            modal->rows[0].asset=="visible_picture" && game.act_modal(modal->request,2,3)==-1 &&
            game.act_modal(modal->request,2,2)==0,"starts on the first page with usable pictures");
        modal=game.step_frame(1000).modal;
        require(modal && modal->page==2 && modal->rows[0].asset=="locked_picture" && modal->rows[0].flags==0 &&
            game.act_modal(modal->request,0,0)==1,"print back should open select without stepping the story");
        modal=game.state().modal;
        require(modal && modal->mode==nnn::RuntimeMode::SelectHint && game.act_modal(modal->request,0,0)==2,
            "select hint back resumes the VM");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::SelectZukan && modal->rows.size()==2 &&
            modal->rows[0].id==2 && modal->rows[1].id==31 && game.variable(4)==0,"zukan bit blocks and reset");
        const auto grid_id=modal->request;
        require(game.act_modal(grid_id,1,1)==-1 && game.act_modal(grid_id,1,31)==0 && game.variable(4)==31 &&
            game.runtime()->preview_story()->vars[4]==31,"detail result is available to the background script");
        modal=game.state().modal;
        require(modal && modal->request!=grid_id && modal->selection==31 && modal->rows.empty() &&
            game.act_modal(grid_id,0,0)==-1 && game.act_modal(modal->request,0,0)==0 && game.variable(4)==0,
            "close detail and reset its result before redrawing the grid");
        modal=game.state().modal;
        require(modal && modal->selection==0 && game.act_modal(modal->request,0,0)==2,"grid back resumes the VM");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintHint && modal->group==2 && modal->page==1,
            "direct PRINTHINT uses the last PC hint group and ignores its script argument");
        temp.text("init/printHint.xtx","hintAllNumber 3\nhint2Number 0\nhint3Number 0\n");
        scene::GameSession no_hints(temp.root,test_options());
        const auto fallback=no_hints.step_frame(0).modal;
        require(fallback && fallback->mode==nnn::RuntimeMode::SelectZukan,
            "no valid child groups must resume the story, without a second empty panel");
    });
    suite.test("ordinary VOICE marks one-based roles separately from voice clips",[]{
        Model model;model.message=true;
        model.code.voice();model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("spt/charaname.xtx","0,header\naa,Character\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        temp.text("init/game.xtx","mustSetVoiceFlag 0\n");
        auto options=test_options();
        scene::GameSession heard(temp.root,options);
        require(heard.step_frame(0).wait==scene::Wait::Dialogue && heard.runtime()->voice_role_heard(1) &&
            !heard.runtime()->voice_played(1) && heard.take_system_save_request(),"ordinary voice role progress");
        scene::GameSession skipped(temp.root,options);
        skipped.set_skip_active(true);
        require(skipped.step_frame(0).wait==scene::Wait::Dialogue && !skipped.runtime()->voice_role_heard(1),
            "skip suppresses role progress when mustSetVoiceFlag is off");
        temp.text("init/game.xtx","mustSetVoiceFlag 1\n");
        scene::GameSession required(temp.root,options);
        required.set_skip_active(true);
        require(required.step_frame(0).wait==scene::Wait::Dialogue && required.runtime()->voice_role_heard(1),
            "mustSetVoiceFlag marks roles even while skipping");
    });
    suite.test("term and voice menus use global flags, filter unavailable data and keep source return destinations",[]{
        Model model;model.message=true;
        model.code.number(0x3333006dU,{0});
        model.code.number(nnn::audio::set_voice_flag,{17});
        model.code.user(0);model.code.user(1);model.code.user(2);model.code.user(3);
        model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\nPrintTermIsDefault 1\nListenVoiceIsDefault 1\n"
            "PrintCalendarIsDefault 1\nCardSystemIsDefault 1\n");
        temp.text("spt/command.xtx","printterm,0\nlistenvoice,0\nprintcalendar,0\ncardsystem,0\n");
        temp.text("init/printTerm.xtx","termTypeNumber 2\ntermPerPage 1\n");
        temp.text("spt/termList.xtx","Zebra,1,0,zebra\nAlpha,1,0,alpha\nMissing,1,0,absent\nOther,2,0,other\n");
        temp.text("nya/term/zebra.xtx","Zebra description\n");
        temp.text("nya/term/alpha.xtx","Alpha description\n");
        temp.text("nya/term/other.xtx","Other description\n");
        temp.text("init/listenVoice.xtx","voiceCharaNumber 1\nvoicePerPage 1\n");
        temp.text("nya/charaVoiceList1.xtx","1,line,Unlocked\n0,raw,Default\n");
        Bytes flags(48,0);
        const std::string header="VOICEFLAGANDNAME",filename="line";
        std::copy(header.begin(),header.end(),flags.begin());
        std::copy(filename.begin(),filename.end(),flags.begin()+32);
        le32(flags,16,1);le32(flags,44,17);
        temp.write("spt/voiceflag.tbl",flags);
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        temp.write("cdvaw/ra/raw.vaw",pcm_vaw(1,44100,8,{178,188,198,208}));
        auto options=test_options();
        scene::GameSession game(temp.root,options);
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintTerm && modal->pages==2 && modal->rows.size()==1 &&
            modal->rows[0].id==2 && modal->rows[0].label=="???" &&
            game.runtime()->term_unlocked(0) && game.runtime()->voice_played(17) &&
            game.take_system_save_request(),"system instructions and filtered title ordering");
        const int term=modal->request;
        require(game.act_modal(term,1,2)==0 && game.state().modal->text==std::vector<std::string>{"Alpha","description"} &&
            game.runtime()->term_read(1) && !game.runtime()->term_unlocked(1) && game.take_system_save_request(),
            "the source permits inspecting a locked term without unlocking it");
        require(game.act_modal(term,5,1)==0 && game.state().modal->group==1 && game.state().modal->text.empty() &&
            game.state().modal->rows[0].id==4 && game.act_modal(term,5,0)==0 &&
            game.act_modal(term,2,1)==0 && game.state().modal->rows[0].flags==(scene::ScriptModalRow::Enabled|scene::ScriptModalRow::New) &&
            game.act_modal(term,1,1)==0 &&
            game.state().modal->rows[0].flags==(scene::ScriptModalRow::Enabled|scene::ScriptModalRow::Selected),
            "tab/page reset and first read markers");
        require(game.act_modal(term,0,0)==2,"term back resumes its script caller");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::ListenVoice && modal->return_mode==nnn::RuntimeMode::Omake &&
            modal->rows[0].asset=="line" && game.act_modal(modal->request,1,1)==0 &&
            game.audio().state().voices[0].active,"voice flag and ch0 replay");
        require(game.abort_modal(modal->request,"unavailable background")==0 &&
            game.step_frame(0).wait==scene::Wait::Dialogue,"a failed script modal resumes, and unavailable classes do not stall");
        nnn::SystemEvent legacy;
        legacy.opcode=nnn::audio::set_voice_flag;legacy.parameters={23};
        require(game.audio().submit(legacy).empty() && !game.runtime()->voice_played(23),"legacy audio-only flag fixture");
        const auto snapshot=game.snapshot();
        temp.write("spt/voiceflag.tbl",Bytes{0});
        scene::GameSession degraded(temp.root,options);
        degraded.runtime()->set_voice_played(42);
        degraded.restore_snapshot(snapshot);
        require(degraded.runtime()->voice_played(23) && degraded.runtime()->voice_played(42),
            "older audio flags migrate without replacing global progress");
        require(degraded.open_modal(nnn::RuntimeMode::ListenVoice,nnn::RuntimeMode::Title,true),"invalid voice table can retain normal rows");
        modal=degraded.state().modal;
        temp.write("cdvaw/ra/raw.vaw",Bytes{0}); // The indexed source becomes undecodable before replay.
        require(modal && modal->pages==1 && modal->rows.size()==1 && modal->rows[0].id==2 &&
            degraded.act_modal(modal->request,1,2)==3 &&
            degraded.abort_modal(modal->request,"view unavailable")==static_cast<int>(nnn::RuntimeMode::Title) &&
            degraded.state().wait==scene::Wait::Dialogue,"last physical source failure restores the caller and story wait");
        temp.text("spt/termList.xtx","Missing,1,0,absent\n");
        temp.text("nya/charaVoiceList1.xtx","1,line,NeedsFlags\n");
        scene::GameSession unavailable(temp.root,options);
        require(unavailable.step_frame(0).wait==scene::Wait::Dialogue,"entirely invalid catalogues must not suspend the script");
    });
    suite.test("result acknowledgements and achievements retain PC progression and result hover voice is one-shot",[]{
        Model model;model.message=true;
        model.code.user(0);model.code.user(1);model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\nresultFlag 1\nPrintResultIsDefault 1\nPrintAchievementIsDefault 1\n");
        temp.text("spt/command.xtx","printresult,0\nprintachievement,0\n");
        temp.text("init/printResult.xtx","resultsMax 2\nresultsNumberX 1\nresultsNumberY 1\n"
            "dialogFlag 1\nvoiceFlag 1\nvoiceStartWait 2\nnextMode title\n");
        temp.text("nya/resultDesc.xtx","dummy,!,fixed,@,@,@,@,@\nOne,line,First,@,@,@,@,@\nTwo,!,Second,@,@,@,@,@\n");
        temp.text("init/printAchievement.xtx","achievementNumber 2\nachievementType1 endingrange\n"
            "achievementParamNumber1 2\nachievement1Param1 0\nachievement1Param2 1\n"
            "achievementType2 ending\nachievementParamNumber2 1\nachievement2Param1 2\n");
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        auto options=test_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        options.runtime->set_result_if_clear(1,1);options.runtime->set_result_if_clear(2,1);
        options.runtime->set_achievement(0,100);options.runtime->set_achievement(1,100);
        options.runtime->set_achievement(2,25);
        scene::GameSession game(temp.root,options);
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::MyPrintResult && modal->selection==1 &&
            modal->return_mode==nnn::RuntimeMode::Title && modal->rows[0].flags==scene::ScriptModalRow::New,
            "first pending result and configured return mode");
        const int first=modal->request;
        require(game.act_modal(first,0,0)==-1 && game.act_modal(first,4,2)==-1 &&
            game.act_modal(first,4,1)==0 && game.runtime()->result_value(1)==2 &&
            game.state().modal->page==1 && game.state().modal->selection==2 &&
            game.act_modal(first,4,2)==-1,"ordered acknowledgements and stale request rejection");
        require(game.abort_modal(game.state().modal->request,"missing dialog art")==0 &&
            game.runtime()->result_value(2)==1,"failure preserves unacknowledged progress");
        require(game.open_modal(nnn::RuntimeMode::MyPrintResult,nnn::RuntimeMode::Omake),
            "an external visit restores the real pending result");
        require(game.act_modal(game.state().modal->request,4,2)==0,"confirm the remaining result");
        const int hover=game.state().modal->request;
        require(game.act_modal(hover,2,0)==0 && game.act_modal(hover,3,1)==0 &&
            game.state().modal->group==1 && game.state().modal->text==std::vector<std::string>{"First"},
            "result description tracks the currently hovered row");
        const auto plays=game.audio().stats().plays;
        game.advance_modal(hover,1);
        require(game.audio().stats().plays==plays,"voice played before source wait");
        game.advance_modal(hover,1);game.advance_modal(hover,20);
        require(game.audio().stats().plays==plays+1 && game.act_modal(hover,3,0)==0 &&
            game.state().modal->text.empty() && game.act_modal(hover,0,0)==2,"sustained hover plays exactly once");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintAchievement && modal->return_mode==nnn::RuntimeMode::Omake &&
            modal->rows.size()==2 && modal->rows[0].flags==scene::ScriptModalRow::Selected &&
            modal->rows[0].detail=="100" && modal->rows[1].detail=="25","source achievement completion and percentages");
    });
    suite.test("heroine carousel and object attachments only write original choices and restore selection state",[]{
        Model model;model.message=true;
        model.code.user(0);model.code.print(1);model.code.user(1,{2});model.code.print(2);
        model.code.user(0);model.code.print(3);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","SelectHeroinIsDefault 1\nSelectObjectIsDefault 1\n"
            "PrintStatusClassDisable 0\nPrintPartyClassDisable 0\nexpModeCheckByVarNumber 4\n"
            "expModeCheckByVarMode1 38\nexpModeCheckByVarName1 faceB\n"
            "expModeCheckByVarMode2 38\nexpModeCheckByVarName2 sysAppearB\n"
            "expModeCheckByVarMode3 49\nexpModeCheckByVarName3 faceA\n"
            "expModeCheckByVarMode4 43\nexpModeCheckByVarName4 unresolved\n");
        temp.text("spt/command.xtx","selectheroin,0\nselectobject,1\n");
        std::string variables="faceA\nfaceB\nnext\nheroResult\ntype\nobjResult\naddResult\nhidden\nlocked\naddA\naddB\nhover\n";
        for (int id=12;id<200;++id) variables+="v"+std::to_string(id)+"\n";
        variables+="sysFaceA\nsysFaceB\nsysNext\nsysAppearA\nsysAppearB\n";
        Bytes encoded(variables.begin(),variables.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","0\n2\n1\n9\n0\n7\n8\n0\n0\n1\n1\n0\n");
        temp.text("init/printStatus.xtx","set1_1VarName faceB\n");
        temp.text("init/printParty.xtx","oldVersion 1\nparty1Filename a\n");
        temp.text("init/selectHeroin.xtx","heroinPrintMax 2\nheroinVarName1 sysFaceA\nheroinVarName2 sysFaceB\n"
            "nextButtonFlag 1\nnextButtonVarName sysNext\nreturnVarName heroResult\n");
        temp.text("nya/heroin.xtx","a\nb\nc\nd\n");
        temp.write("ta/a.dwq",asset("tiny_red"));temp.write("ta/d.dwq",asset("tiny_green"));
        temp.text("init/selectObject.xtx","objectTypeVarName type\nselectObjectMax 2\nresultVarName objResult\n"
            "resultAddVarName addResult\nonButtonVarName hover\nautoPicCannotOk 1\n");
        temp.text("init/selectObjectType2.xtx","objectNumber 2\naddObjectNumber 2\nobjectSelectOkVarName1 locked\n"
            "objectAppearVarName1 sysAppearA\nobjectAppearVarName2 sysAppearB\naddVarName1 addA\naddVarName2 addB\n");
        auto options=test_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        options.runtime->set_system_variable(0,1);options.runtime->set_system_variable(1,2);
        options.runtime->set_system_variable(2,1);options.runtime->set_system_variable(3,1);
        scene::GameSession game(temp.root,options);
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::SelectHeroin && modal->group==3 && modal->selection==1 &&
            modal->rows.size()==2 && modal->rows[1].asset=="ta/d","original face/slot mapping and Next flag");
        const auto hero_request=modal->request;
        require(game.act_modal(hero_request,2,1)==0 && game.state().modal->selection==2 &&
            game.variable(3)==9 && game.modal_savable(),"rotation only changes selection until OK");
        using Mode=nnn::RuntimeMode;
        const auto hero_word=game.state().word;
        require(!game.menu_extension_enabled(Mode::PrintStatus) && game.menu_extension_enabled(Mode::PrintParty) &&
            game.menu_extension_enabled(Mode::PrintTerm) && !game.open_modal(Mode::PrintStatus,Mode::SelectHeroin),
            "a last bound extension gate uses live SYS while unresolved and index zero allow access");
        options.runtime->set_system_variable(4,1);
        require(game.menu_extension_enabled(Mode::PrintStatus) && !game.open_modal(Mode::PrintStatus,Mode::PrintMessage) &&
            game.open_modal(Mode::PrintStatus,Mode::SelectHeroin),"only the real modal caller can open a child");
        const auto child=game.state().modal->request;
        require(child!=hero_request && game.state().modal->return_mode==Mode::SelectHeroin && !game.modal_savable() &&
            !game.open_modal(Mode::PrintParty,Mode::PrintStatus) && game.act_modal(hero_request,4,2)==-1 &&
            game.step_frame(0).word==hero_word,"only the child owns input while the same VM remains suspended");
        require(game.act_modal(child,0,0)==2 && game.state().modal->request==hero_request &&
            game.state().modal->selection==2 && game.mode()==static_cast<int>(Mode::SelectHeroin) &&
            game.abort_modal(child,"stale child")==-1 && game.modal_savable(),
            "child Back restores the exact parent request, selection and save state");
        require(game.open_modal(Mode::PrintStatus,Mode::SelectHeroin) &&
            game.abort_modal(game.state().modal->request,"missing child art")==static_cast<int>(Mode::SelectHeroin) &&
            game.state().modal->request==hero_request && game.state().word==hero_word,
            "unavailable child returns to the parent without stepping the interpreter");
        options.runtime->set_system_variable(4,0);
        const auto pending_hero=game.snapshot();
        require(game.act_modal(hero_request,6,0)==0 && game.state().modal->selection==2,
            "menu return revalidates the carousel while retaining its selection");
        options.runtime->set_system_variable(1,0);
        game.restore_snapshot(pending_hero);
        require(game.state().modal && game.state().modal->selection==1 && game.variable(201)==0 && game.variable(3)==9,
            "live SYS can hide a saved heroine without invalidating the slot");
        options.runtime->set_system_variable(0,0);options.runtime->set_system_variable(2,0);
        game.restore_snapshot(pending_hero,[](const auto& saved){return saved.wait==scene::Wait::Modal;});
        require(game.state().wait==scene::Wait::Running && game.variable(3)==9,
            "no live heroine or Next consumes only the already-dispatched instruction");
        options.runtime->set_system_variable(0,1);options.runtime->set_system_variable(1,2);
        options.runtime->set_system_variable(2,1);
        game.restore_snapshot(pending_hero);
        modal=game.state().modal;
        require(modal && modal->request!=hero_request && modal->selection==2 && game.variable(3)==9 &&
            game.act_modal(hero_request,4,2)==-1 && game.act_modal(modal->request,4,1)==-1 &&
            game.act_modal(modal->request,4,2)==2 && game.variable(3)==2,
            "saved carousel waits at the same PC with a new request and does not commit until OK");
        const auto dialogue=game.step_frame(0);
        require(dialogue.wait==scene::Wait::Dialogue && game.open_modal(Mode::PrintParty,Mode::PrintMessage) &&
            game.state().modal->return_mode==Mode::PrintMessage && game.act_modal(game.state().modal->request,0,0)==2 &&
            game.state().wait==scene::Wait::Dialogue && game.state().word==dialogue.word &&
            game.state().dialogue.sequence==dialogue.dialogue.sequence,"a direct live extension returns to the same dialogue");
        scene::InputState advance;advance.advance=true;
        modal=game.step_frame(0,advance).modal;
        require(modal && modal->mode==nnn::RuntimeMode::SelectObject && modal->group==2 && modal->rows.size()==3 &&
            modal->rows[0].id==1 && modal->rows[0].flags==0 && modal->rows[1].id==-1 && modal->rows[1].flags==0 &&
            modal->rows[2].id==-2 && modal->rows[2].detail=="1" && game.variable(4)==2,
            "typed object list and last attachment mapping");
        const auto object_request=modal->request;
        require(game.act_modal(object_request,1,1)==-1 && game.act_modal(object_request,1,-1)==-1 &&
            game.act_modal(object_request,3,1)==0 && game.variable(11)==1 && game.variable(5)==7 && game.modal_savable(),
            "invalid choices and hover do not commit results");
        const auto pending_object=game.snapshot();
        require(game.act_modal(object_request,6,0)==0 && game.state().modal->selection==0 &&
            game.variable(11)==0 && game.variable(5)==7,"object menu return clears hover and rebuilds choices");
        auto corrupt=pending_object;
        nnn::snapshot::Reader prefix(corrupt);
        prefix.raw(9);
        std::uint32_t period=0,word=0,remaining=0;std::uint8_t wait=0;std::string script_name;
        prefix(period,wait,script_name,word,remaining);
        le32(corrupt,corrupt.size()-prefix.remaining(),static_cast<Word>(nnn::RuntimeMode::SelectHeroin));
        bool rejected=false;
        try { game.restore_snapshot(corrupt); } catch (const std::runtime_error&) { rejected=true; }
        require(rejected && game.variable(11)==0 && game.variable(5)==7,"mismatched saved modal cannot commit state");
        options.runtime->set_system_variable(3,0);options.runtime->set_system_variable(4,1);
        game.restore_snapshot(pending_object);
        require(game.state().modal && game.state().modal->selection==0 && game.variable(11)==0 &&
            game.state().modal->rows[0].id==2 && game.variable(203)==0 && game.variable(5)==7,
            "live SYS hides the saved object hover without overwriting current globals");
        options.runtime->set_system_variable(4,0);
        game.restore_snapshot(pending_object);
        require(game.state().wait==scene::Wait::Running && game.variable(5)==7 && game.variable(6)==8,
            "no live object safely resumes without writing either result");
        options.runtime->set_system_variable(3,1);
        game.restore_snapshot(pending_object);
        modal=game.state().modal;
        require(modal && modal->request!=object_request && modal->selection==1 &&
            modal->arguments==std::vector<nnn::Value>{2} && game.variable(11)==1 &&
            game.act_modal(modal->request,1,-2)==2 && game.variable(5)==1 && game.variable(6)==2,
            "attachment can choose an otherwise unselectable visible object");
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"continue after object");
        const auto native=game.snapshot(),original=game.export_pc_save();
        auto old_native=native;
        le32(old_native,4,8);old_native.erase(old_native.begin()+8); // Exact v8 header and unchanged remaining fields.
        game.restore_snapshot(old_native);
        modal=game.step_frame(0,advance).modal;
        require(modal && modal->selection==1 && game.abort_modal(modal->request,"missing controls")==0 &&
            game.variable(3)==2,"v8 reader defaults to first portrait and fallback preserves result");
        game.restore_snapshot(native);
        modal=game.step_frame(0,advance).modal;
        require(modal && modal->selection==2 && game.act_modal(modal->request,4,0)==2 && game.variable(3)==1,
            "v9 restores the original portrait while explicit Next writes 1");
        game.restore_pc_save(original);
        modal=game.step_frame(0,advance).modal;
        require(modal && modal->selection==2,"PC STATUS restores last heroine");
    });
    suite.test("inventory inspection is read only and shop confirms both original variable writes together",[]{
        Model model;model.message=true;model.code.user(0);model.code.user(1);model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","PrintItemIsDefault 1\nShopIsDefault 1\n");
        temp.text("spt/command.xtx","printitem,0\nshop,0\n");
        std::string variables="amount\nshown\nseen\n";
        for (int id=3;id<200;++id) variables+="v"+std::to_string(id)+"\n";
        variables+="points\nstock\n";
        Bytes encoded(variables.begin(),variables.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","2\n1\n0\n");
        temp.text("init/printItem.xtx","itemBlockX 1\nitemBlockY 1\n");
        temp.text("nya/haveItem.xtx","%7,1,amount,owned,One,Base,!Two,Variant\n");
        temp.text("init/shop.xtx","angouFlag 0\npointVarName points\nitemBlockX 1\nitemBlockY 1\n"
            "appearVar1 seen\ncanSelectLimit 1\ncanSelectNoPoint 1\n");
        temp.text("nnndir/shopItem.txt","%1,1,3,1,Potion,potion,shown,stock,Description\n"
            "%2,1,99,0,Large,large,shown,stock,TooMuch\n");
        auto options=test_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        options.runtime->set_system_variable(0,7);
        scene::GameSession game(temp.root,options);
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintItem && modal->rows[0].label=="Two" &&
            modal->rows[0].asset=="sys/owned_2" && game.act_modal(modal->request,1,1)==0 &&
            game.state().modal->text==std::vector<std::string>{"Variant"} && game.variable(0)==2,
            "quantity-specific detail must not change the inventory");
        require(game.act_modal(game.state().modal->request,0,0)==0 &&
            game.state().modal->selection==0 && game.act_modal(game.state().modal->request,0,0)==2,
            "item detail Back stays on the same page before leaving");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::Shop && modal->balance==7 && modal->pages==2 &&
            (modal->rows[0].flags&scene::ScriptModalRow::PurchaseEnabled)!=0,"shop points and affordability");
        require(game.act_modal(modal->request,1,1)==0 && game.variable(2)==1 &&
            game.variable(200)==7 && game.variable(201)==0 &&
            game.act_modal(game.state().modal->request,0,0)==0 && game.variable(200)==7,
            "inspection sets only the configured seen bit; Cancel does not purchase");
        require(game.act_modal(game.state().modal->request,1,1)==0,"choose after cancel");
        const int buy=game.state().modal->request;
        require(game.act_modal(buy,4,2)==-1 && game.act_modal(buy,4,1)==0 &&
            game.act_modal(buy,4,1)==-1 && game.variable(200)==4 && game.variable(201)==1 &&
            game.take_system_save_request() && game.state().modal->balance==4 &&
            (game.state().modal->rows[0].flags&scene::ScriptModalRow::SoldOut)!=0,
            "successful purchase atomically updates global point and inventory vars once");
        require(game.act_modal(game.state().modal->request,2,1)==0 &&
            game.act_modal(game.state().modal->request,1,2)==0 &&
            game.act_modal(game.state().modal->request,4,2)==0 && game.variable(200)==4 &&
            game.variable(201)==1,"unaffordable item can be inspected but never purchased");
    });
    suite.test("status preserves signed order and party commits only bound controls",[]{
        Model model;model.message=true;model.code.user(0);model.code.user(1);model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","PrintStatusIsDefault 1\nPrintPartyIsDefault 1\n");
        temp.text("spt/command.xtx","printstatus,0\nprintparty,0\n");
        std::string names="placeA\nplaceB\nlayout\nparam\nextra\nvisible\nmember\nhp\netcData\ntextVar\n";
        for (int id=10;id<200;++id) names+="v"+std::to_string(id)+"\n";
        names+="globalGraph\n";
        Bytes encoded(names.begin(),names.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","-1\n2\n0\n1\n-1\n-1\n1\n17\n23\n3\n");
        const std::string controls="setNumber 2\ncontrolVarName1 placeA\ncontrolVarName2 placeB\n"
            "setPlaceSetNumber 2\nsetPlaceSelectVarName layout\nuseRadio 1\n";
        temp.text("init/printStatus.xtx",controls+"effectTime 2\nset1_1VarName hp\nset2_1VarName globalGraph\n"
            "freePrintFlag 1\ntitleIsFreePrint 1\nprintoverrapIsFreePrint 2\n");
        temp.text("init/printParty.xtx",controls+"effectTime 99\nparamOffVarName1 param\netc1ControlVarName extra\n"
            "freePrintFlag 1\ntitleIsFreePrint 1\nprintmessageIsFreePrint -1\n");
        temp.text("init/faceStatusList.xtx","statusPrintVarName visible\nstatus1PlayerVarName member\n"
            "textNumber 2\ntext1Type 3\ntext1_1VarName textVar\ntext2Type 2\ntext2_1VarName textVar\n"
            "suujiNumber 1\ndata1_1VarName hp\n"
            "etcNumber 1\netc1VarName etcData\n");
        auto options=test_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        require(options.runtime->set_system_replacement(3,"Native text"),"seed original replacement");
        options.runtime->set_system_variable(0,61);
        auto story=std::make_shared<nnn::PreviewStoryState>();
        story->vars[0]=-2;story->vars[1]=1;story->vars[2]=1;story->vars[5]=-1;
        story->vars[6]=1;story->vars[7]=99;story->vars[200]=1234;
        story->replacements={"","","","Story text"};
        options.runtime->set_preview_story(story);
        const auto detail=[](const scene::ScriptModal& modal,const std::string& key) {
            for (const auto& row:modal.rows) if (row.label==key) return row.detail;
            return std::string{};
        };
        scene::GameSession game(temp.root,options);
        const auto mode=game.mode();
        auto overlay=game.status_overlay(nnn::RuntimeMode::PrintStatus,nnn::RuntimeMode::Title,true);
        require(overlay && overlay->request==0 && overlay->selection==100 && overlay->group==1 &&
            detail(*overlay,"set1_1varname")=="99" && detail(*overlay,"set2_1varname")=="61" &&
            (overlay->rows[0].flags&scene::ScriptModalRow::Enabled)==0,
            "title free print reads committed story locals and live system variables");
        overlay=game.status_overlay(nnn::RuntimeMode::PrintParty,nnn::RuntimeMode::Title,true);
        require(overlay && detail(*overlay,"local3")=="Story text" && detail(*overlay,"system3")=="Native text" &&
            game.variable(7)==17 && game.mode()==mode && !game.state().modal &&
            !game.status_overlay(nnn::RuntimeMode::PrintParty,nnn::RuntimeMode::PrintMessage) &&
            game.status_overlay(nnn::RuntimeMode::PrintStatus,nnn::RuntimeMode::PrintOverlap),
            "free print is read only and uses the original per-mode names and positive flags");
        auto modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintStatus && modal->rows[0].detail=="-1" &&
            modal->selection==0 && detail(*modal,"set1_1varname")=="17" &&
            game.act_modal(modal->request,2,1)==-1 && game.variable(0)==-1,"entry does not mutate order and opening gates edits");
        game.advance_modal(modal->request,1);
        require(game.state().modal->selection==50 && game.act_modal(modal->request,2,1)==-1,"effect counts original frames");
        game.advance_modal(modal->request,1);
        require(game.act_modal(modal->request,2,1)==0 && game.variable(0)==-2 && game.variable(1)==1 &&
            game.act_modal(modal->request,1,1)==-1,"swap keeps each sign and rejects a stale press");
        require(game.act_modal(game.state().modal->request,5,1)==0 && game.variable(2)==1 &&
            game.state().modal->group==1 && game.act_modal(game.state().modal->request,0,0)==2,"layout writes zero-based and Back resumes");
        modal=game.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintParty && modal->rows[0].detail=="-2" &&
            detail(*modal,"statusprintvarname")=="-1" && detail(*modal,"data1_1varname")=="17" &&
            detail(*modal,"system3")=="Native text" && modal->selection==100,"modern data and nonzero draw gate");
        require(game.act_modal(modal->request,1,-1)==0 && game.variable(3)==0 && game.variable(4)==-1 &&
            game.act_modal(game.state().modal->request,1,-1001)==0 && game.variable(4)==2 &&
            game.variable(0)==-2,"party param and etc switches use one minus current without rewriting unrelated data");
        require(game.act_modal(game.state().modal->request,0,0)==2 && game.step_frame(0).wait==scene::Wait::Dialogue,
            "party leaves to the suspended script");

        TempGame old(model);
        old.text("init/game.xtx","PrintStatusIsDefault 1\nPrintPartyIsDefault 1\n");
        old.text("spt/command.xtx","printstatus,0\nprintparty,0\n");
        old.text("init/printStatus.xtx","setNumber 0\n");
        old.text("init/printParty.xtx","oldVersion 1\nprintNumber 2\nstatusNumber 1\n"
            "printByVar 1\nprint1Var unknown\nparty1_1Var unknown\nparty2Filename sys_face\n"
            "freePrintFlag 1\ntitleIsFreePrint 1\n");
        scene::GameSession legacy(old.root,test_options());
        require(!legacy.status_overlay(nnn::RuntimeMode::PrintParty,nnn::RuntimeMode::Title),
            "legacy party stays in its read-only modal");
        modal=legacy.step_frame(0).modal;
        require(modal && modal->mode==nnn::RuntimeMode::PrintParty && detail(*modal,"print1var")=="1" &&
            detail(*modal,"print2var")=="2" && detail(*modal,"party1_1var")=="-1" &&
            legacy.act_modal(modal->request,1,1)==-1 && legacy.act_modal(modal->request,0,0)==2,
            "empty graphs pass through and the old party view retains its read-only roster defaults");
    });
    suite.test("legacy chart callbacks, original checkpoints and nonzero PC state round trip",[]{
        Model model;model.message=true;
        model.code.number(nnn::audio::music,{1,bits(-1),0,0,0});
        model.code.add({5,0x66660004U,0,1,0x900003e9U}); // genzaichi(1001)
        model.code.add({6,0x66660004U,1,2,0x900003ebU,0x90000000U}); // eraberu(1003,0)
        model.code.print(1);
        model.command_adjust.push_back(model.code.add({5,0x66660003U,0,0,0}));
        const auto continuation=model.code.pc();
        model.code.print(2);
        model.command_adjust.push_back(model.code.add({5,0x66660003U,0,0,1}));
        model.code.print(3);model.code.end();
        TempGame temp(model);
        temp.text("spt/bgmlist.xtx","first,First\n");
        temp.write("wgq/first.wgq",read_file(fixtures/"assets/tone_first.wgq"));
        temp.text("init/game.xtx","extSaveDataNumber 1\nextSaveDataSize1 11280\n");
        temp.text("init/chart.xtx","chartListNumber 1\nbasicChartNumber 1\nslotSizeX 1\nslotSizeY 1\n");
        temp.text("chart/chart1.xtx","1800 @1001 1 100 100 1002 1003 First @1002 1 200 200 Second @1003 1 300 300 Locked\n");
        temp.text("spt/command.xtx","chartmap,d\n");
        temp.text("spt/function.xtx","genzaichi,d,eraberu,d,");
        const std::string now="\x83\x58\x83\x8d\x83\x62\x83\x67\x94\xd4\x8d\x86";
        const std::string prior="\x8d\xc5\x8f\x49\x91\x49\x91\xf0\x92\x6e";
        const std::string page="\x8d\xa1\x95\x5c\x8e\xa6\x82\xb5\x82\xc4\x82\xa2\x82\xe9\x83\x7d\x83\x62\x83\x76";
        const std::string current="\x8c\xbb\x8d\xdd\x92\x6e",reserved="\x8c\xa9\x82\xbd\x97\x5c\x96\xf1";
        const std::string names=now+'\n'+prior+'\n'+page+'\n'+current+'\n'+reserved+'\n';
        Bytes variable_names(names.begin(),names.end());for (auto& byte:variable_names) byte^=0xffU;
        temp.write("spt/var.fxf",variable_names);
        for (int sheet=1;sheet<=4;++sheet)temp.write("sys/ta_chart_button1_"+std::to_string(sheet)+".dwq",asset("tiny_red"));
        auto options=test_options();options.width=800;options.height=600;
        auto layout=std::make_shared<scene::pc::DirectorySaveLayout>(*options.save_layout);
        layout->extension_code_base=9;layout->files.status_bytes=scene::pc::legacy_status_bytes;
        layout->files.layer_records=16;layout->files.message_width=scene::pc::legacy_message_width;layout->files.registers_okikae=false;
        options.save_layout=layout;
        const auto storage=temp.root/"private";
        const auto target_path=storage/"mushiex/chart1/slot1002.dat";
        scene::GameSession game(temp.root,options);game.set_chart_storage(storage);
        require(game.legacy_chart() && scene::GameSession::uses_legacy_chart(temp.root),"Old chart configuration was not bound");
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.variable(0)==1001 && game.variable(3)==1001,
            "genzaichi did not execute before the first dialogue");
        nnn::chart::Graph graph(temp.root,800,600,{},nnn::chart::Variant::LegacyChart);
        const auto checkpoint_bytes=read_file(storage/"mushiex/chart1/slot1001.dat");
        const auto checkpoint=scene::legacy_chart::parse_node(checkpoint_bytes,graph);
        require(checkpoint.status.game_mode==51 && checkpoint.status.adjust_version==0 && checkpoint.vars[0]==1001 &&
            checkpoint.status.bgm_plays==-1,
            "Old node checkpoint did not retain raw function continuation and private PC mode");
        require(scene::GameSession::validate_chart_file(temp.root,"MUSHIEX/CHART1/SLOT1001.DAT",checkpoint_bytes),
            "Archive validation rejected a canonical original node with case-insensitive PC spelling");
        for (const auto* bad:{"../mushiex/chart1/slot1001.dat","mushiex/chart01/slot1001.dat","mushiex/chart1/slot01001.dat",
                "mushiex/chart2/slot1001.dat","mushiex/chart1/slot1999.dat","emberfall.chart/chart1/slot1001.dat"})
            require(!scene::GameSession::validate_chart_file(temp.root,bad,checkpoint_bytes),"Archive node path bypassed the graph contract");
        require(scene::GameSession::validate_chart_file(temp.root,"mushiex/mita.dat",Bytes(10004)) &&
            scene::GameSession::validate_chart_file(temp.root,"mushiex/tsuka.dat",Bytes(10000)) &&
            !scene::GameSession::validate_chart_file(temp.root,"mushiex/mita.dat",Bytes(10000)) &&
            !scene::GameSession::validate_chart_file(temp.root,"mita.dat",Bytes(10004)) &&
            !scene::GameSession::validate_chart_file(temp.root,"mushiex/chart1/slot1001.dat",Bytes(3)),
            "Legacy archive validation accepted a wrong global layout/location or incomplete checkpoint");
        require(game.runtime()->chart_progress() && game.runtime()->chart_progress()->seen[1001]==1 &&
            !std::filesystem::exists(storage/"mushiex/mita.dat"),"Native callbacks must publish progress without competing with the global file owner");
        scene::InputState click;click.advance=true;
        auto modal=game.step_frame(0,click).modal;
        require(modal && modal->chart && modal->chart->min_scroll==-300 && modal->selection==1001 && game.modal_savable(),
            "chartmap did not create the original chart view");
        const auto saved=game.export_pc_save();const auto pc=scene::pc::parse_save(saved);
        require(pc.status.game_mode==51 && pc.status_bytes==scene::pc::legacy_status_bytes && pc.extensions.size()==1 &&
            pc.extensions[0].size()==11280 && pc.extensions[0][1003/8]==8,"Nonzero disabled state was not exported through EXT1");
        require(pc.status.message_count==1 && pc.status.last_message_id==1 && pc.messages[0]=="M",
            "Chart PC save discarded its retained print buffer");
        require(scene::GameSession::inspect_pc_save(saved,0).summary.empty(),
            "Chart exposed inactive story text as its current summary");
        auto restored_options=options;restored_options.runtime=game.runtime()->fork();
        scene::GameSession restored(temp.root,restored_options);restored.set_chart_storage(storage);
        restored.restore_pc_save(saved);
        require(restored.state().modal && restored.state().modal->selection==1001 &&
            scene::pc::parse_save(restored.export_pc_save()).extensions==pc.extensions,"PC mode 51 failed to restore chart state");
        require(restored.act_modal(restored.state().modal->request,7,-300)==0,"Legacy chart minimum scroll was rejected");
        const auto native=restored.snapshot();nnn::snapshot::Reader inspect(native);scene::GameSession::inspect_snapshot(inspect);
        restored.restore_snapshot(native);
        require(restored.state().modal && restored.state().modal->chart->scroll==-300,"Negative chart scroll did not survive native restore");
        const auto pointer=[](int x,int y){return x*65536+y;};
        require(restored.act_modal(restored.state().modal->request,1,pointer(200,500))==4 &&
            !std::filesystem::exists(target_path) &&
            restored.act_modal(restored.state().modal->request,8,0)==2 && restored.variable(0)==1002 && restored.variable(1)==1002,
            "Forward legacy selection did not commit slot and last-selection variables");
        const auto bytes=read_file(target_path);
        const auto next=scene::legacy_chart::parse_node(bytes,graph);
        require(next.status.game_mode==51 && next.status.adjust_version==0 && next.status.vm[0].pc==static_cast<int>(continuation) &&
            next.vars[0]==1002 && next.vars[1]==1002 && next.vars[2]==1 && next.vars[3]==1002 && next.vars[4]==1002 &&
            restored.variable(3)==1002 && restored.variable(4)==1002,
            "Forward legacy checkpoint did not capture the selected node and raw chartmap continuation");
        require(next.run.move_road[1001]==1 && next.run.can_select==scene::legacy_chart::parse_extension(pc.extensions[0],graph).can_select &&
            restored.runtime()->chart_progress()->traversed[1001]==1 && restored.take_system_save_request(),
            "Selected edge or enabled state was lost from the checkpoint or global progress");
        require(restored.step_frame(0).wait==scene::Wait::Dialogue && restored.state().dialogue.message_id==2,
            "Chart selection did not resume the actual script");
        require(restored.step_frame(0,click).modal.has_value() && restored.runtime()->chart_progress()->seen[1002]==1,
            "Entering the legacy chart did not mark the single-route selection seen");

        auto cold_options=options;cold_options.runtime=restored.runtime()->fork();
        cold_options.runtime->set_system_variable(5,91);
        scene::GameSession cold(temp.root,cold_options);cold.set_chart_storage(storage);
        cold.restore_pc_save(restored.export_pc_save());
        const auto revisit=[&](scene::GameSession& session,nnn::Value slot) {
            const auto& view=*session.state().modal;
            const auto point=graph.screen_point(graph.node(slot)->center,view.chart->scroll);
            require(session.act_modal(view.request,1,pointer(point.x,point.y))==0 &&
                session.act_modal(session.state().modal->request,4,1)==4,"Legacy revisit failed its original confirmation flow");
            return session.act_modal(session.state().modal->request,8,0);
        };
        require(revisit(cold,1002)==2 && cold.state().word==continuation && cold.variable(0)==1002 &&
            cold.variable(205)==91 && cold.step_frame(0).wait==scene::Wait::Dialogue && cold.state().dialogue.message_id==2 &&
            read_file(target_path)==bytes,"Cold legacy revisit did not restore the forward checkpoint and preserve global variables");
        require(cold.step_frame(0,click).modal.has_value() && revisit(cold,1001)==2 &&
            cold.variable(0)==1001 && cold.variable(1)==checkpoint.vars[1] && cold.variable(4)==checkpoint.vars[4] &&
            cold.step_frame(0).wait==scene::Wait::Dialogue && cold.state().dialogue.message_id==1 &&
            cold.audio().pc_state().music_plays==-1 && !cold.audio().state().bgm.looping,
            "Legacy callback checkpoint did not restore its saved variables, BGM and continuation");
        require(std::none_of(cold.warnings().begin(),cold.warnings().end(),[](const auto& warning){
            return warning.find("Unsupported user function")!=std::string::npos || warning.find("Legacy chart checkpoint:")!=std::string::npos;
        }),"A private callback advanced only through an unsupported fallback");

        auto unavailable_options=options;unavailable_options.runtime=game.runtime()->fork();
        scene::GameSession unavailable(temp.root,unavailable_options);
        unavailable.restore_pc_save(saved);
        const auto warnings_before=unavailable.warnings().size();
        const auto& view=*unavailable.state().modal;
        const auto target=graph.screen_point(graph.node(1002)->center,view.chart->scroll);
        require(unavailable.act_modal(view.request,1,pointer(target.x,target.y))==4 &&
            unavailable.act_modal(unavailable.state().modal->request,8,0)==2 &&
            unavailable.variable(0)==1002 && unavailable.variable(1)==1002 && unavailable.variable(3)==1002 &&
            unavailable.variable(4)==1002 && unavailable.runtime()->chart_progress()->traversed[1001]==1 &&
            unavailable.step_frame(0).wait==scene::Wait::Dialogue && unavailable.state().dialogue.message_id==2,
            "A checkpoint write failure interrupted the selected legacy route");
        require(unavailable.step_frame(0,click).modal.has_value(),"Missing checkpoint fixture did not return to the chart");
        const auto before_missing=scene::pc::parse_save(unavailable.export_pc_save());
        require(revisit(unavailable,1002)==0 && unavailable.state().modal && unavailable.state().modal->selection==1002,
            "A missing legacy checkpoint left the active chart");
        const auto after_missing=scene::pc::parse_save(unavailable.export_pc_save());
        require(before_missing.status.vm[0].pc==after_missing.status.vm[0].pc && before_missing.vars==after_missing.vars &&
            before_missing.extensions==after_missing.extensions && unavailable.warnings().size()==warnings_before+2 &&
            unavailable.warnings()[warnings_before].find("Legacy chart checkpoint:")!=std::string::npos &&
            unavailable.warnings().back().find("Node checkpoint is missing")!=std::string::npos,
            "A missing legacy checkpoint changed story state or failed to report the storage errors");
    });
    suite.test("chart sentinel checkpoints, pending snapshots and validated branch rewinds",[]{
        Model model;model.message=true;
        model.command_adjust.push_back(model.code.add({5,0x66660003U,0,0,0}));
        model.code.add({5,0x66660004U,0,1,0x90000002U});
        model.code.add({6,0x66660004U,1,2,0x900003e8U,0x90000000U});
        model.code.print(1);
        model.command_adjust.push_back(model.code.add({5,0x66660003U,0,0,1}));
        model.code.print(2);
        model.code.end();
        TempGame temp(model);temp.write("fixture.exe",executable_save_fixture(32,32));
        temp.text("init/game.xtx","SelectChartIsDefault 1\nclearAutoAfterLoad 1\nPrintStatusClassDisable 0\n"
            "autoExtDataMode1 printstatus\nautoExtDataMode2 selectchart\n");
        temp.text("init/printStatus.xtx","set1_1VarName now\n");
        temp.text("init/selectChart.xtx","chartListNumber 2\nbasicChartNumber 2\nautoNextOn 1\n"
            "slotSizeX 1\nslotSizeY 1\nslotAreaStartX 0\nslotVarName now\nworkVarName prior\n"
            "savePrintChartFlag 1\nworkVarName2 page\nnewMarkPrintFlag 1\nnewMarkVarName marks\n"
            "setRouteFunctionName reach\nuseSlotOnFunction 1\n");
        temp.text("chart/chart1.xtx","1800\n@1 1 20 30 1000 Root\n");
        temp.text("chart/chart2.xtx","1800\n@1000 1 20 40 1001 Start\n@1001 2 30 55 End\n");
        temp.text("spt/command.xtx","selectchart,0\n");
        temp.text("spt/function.xtx","reach,d,sloton,d,");
        const std::string vars="now\nprior\npage\nmarks\n";
        Bytes var_bytes(vars.begin(),vars.end());
        for (auto& byte:var_bytes) byte^=0xffU;
        temp.write("spt/var.fxf",var_bytes);
        temp.write("sys/ta_chart_button1_1.dwq",asset("tiny_red"));
        auto options=initialization_options();options.width=128;options.height=96;
        const auto storage=temp.root/"private";
        scene::GameSession game(temp.root,options);
        game.set_chart_storage(storage);
        auto modal=game.step_frame(0).modal;
        require(modal && modal->chart && modal->selection==1000 && modal->page==1 && game.variable(0)==1000 &&
            game.variable(1)==1000 && game.variable(2)==1 && game.modal_savable(),
            "initial sentinel checkpoints node 1 then follows its single cross-page edge");
        const nnn::chart::Graph graph(temp.root,128,96);
        const auto initial=read_file(storage/"chart1/slot1.dat");
        require(scene::GameSession::validate_chart_file(temp.root,"emberfall.chart/chart1/slot1.dat",initial) &&
            !scene::GameSession::validate_chart_file(temp.root,"mushiex/chart1/slot1.dat",initial),
            "Standard archive nodes must retain their own path and graph dialect");
        const auto moved=scene::parse_chart_node(read_file(storage/"chart2/slot1000.dat"),graph);
        require(scene::parse_chart_node(initial,graph).vars[1]==0 && moved.run.move_road[0]==1 && moved.vars[2]==1 &&
            game.runtime()->chart_progress()->seen[1]==1 && game.runtime()->chart_progress()->seen[1000]==1,
            "PC node checkpoints and global seen flags are separate");
        auto slot=scene::pc::parse_save(game.export_pc_save());
        const auto chart_bytes=moved.run.can_select.size()*4+moved.run.move_road.size();
        require(slot.status.game_mode==34 && slot.extensions.size()==2 && slot.extensions[0].empty() &&
            slot.extensions[1].size()==chart_bytes && slot.extensions[1][moved.run.can_select.size()*4]==1,
            "chart state follows the original mode registration order");
        std::vector<std::string> substitutions(scene::pc::okikae_count);
        substitutions[0]="PC name";
        slot.extensions.push_back(scene::pc::write_okikae(substitutions));
        const auto slot_with_replacements=scene::pc::write_save(slot);
        slot.extensions.pop_back();
        auto restore_options=options;restore_options.runtime=game.runtime()->fork();
        scene::GameSession restored_chart(temp.root,restore_options);
        restored_chart.set_chart_storage(temp.root/"pc-loaded");
        restored_chart.restore_pc_save(slot_with_replacements);
        const auto& loaded_modal=restored_chart.state().modal;
        const auto loaded_story=restored_chart.runtime()->preview_story();
        require(loaded_modal && loaded_modal->chart && loaded_modal->selection==1000 && loaded_modal->page==1 &&
            loaded_story && loaded_story->replacements==substitutions,
            "ordinary PC slot did not restore the chart and replacement text");
        require(scene::pc::parse_save(restored_chart.export_pc_save()).extensions==slot.extensions,
            "modified replacement text alone added an okikae extension to the classic save");
        const auto loaded_request=loaded_modal->request;
        require(restored_chart.act_modal(loaded_request,1,30*65536+55)==4 &&
            restored_chart.act_modal(loaded_request,8,0)==2 &&
            restored_chart.step_frame(0).wait==scene::Wait::Dialogue &&
            restored_chart.variable(0)==1001,"chart slot resumes the script after a node is chosen");
        const auto snapshot=game.snapshot();
        const auto request=modal->request;
        require(snapshot[4]==10 && game.act_modal(request,7,60)==0 && game.state().modal->chart->scroll==60,
            "chart uses the versioned native save and authoritative scroll");
        require(game.open_modal(nnn::RuntimeMode::PrintStatus,nnn::RuntimeMode::SelectChart) &&
            game.act_modal(game.state().modal->request,0,0)==2 && game.state().modal->request==request &&
            game.state().modal->chart->scroll==60 && game.act_modal(request,7,59)==0,
            "a nested status view restores the chart visit and its native scroll state");
        game.restore_snapshot(snapshot);
        modal=game.state().modal;
        require(modal && modal->selection==1000 && modal->chart->scroll==0 && game.act_modal(request,7,0)==-1,
            "restored chart retains its page and replaces the request identity");
        const auto pointer=[](int x,int y){return x*65536+y;};
        const auto current=[&]{return game.state().modal->request;};
        require(game.act_modal(current(),2,0)==0 && game.act_modal(current(),3,pointer(20,30))==0 &&
            game.state().modal->chart->description==std::vector<std::string>{"Root"} &&
            game.act_modal(current(),1,pointer(20,30))==0 && game.state().modal->chart->pending==1 &&
            !game.modal_savable() && game.act_modal(current(),4,0)==0 && game.variable(0)==1000,
            "warning cancellation stays on the chart without altering the route");
        game.set_system_parameter(nnn::NNNPARAM_AUTOMODE,1);
        game.set_skip_active(true);
        require(game.act_modal(current(),2,1)==0 && game.act_modal(current(),1,pointer(30,55))==4 &&
            game.variable(0)==1000 && !game.modal_savable() && game.act_modal(current(),8,0)==2 &&
            game.variable(0)==1001 && game.variable(1)==1000 && game.variable(3)==2 &&
            game.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==1 && game.skip_active() &&
            game.step_frame(0).wait==scene::Wait::Dialogue && game.runtime()->chart_progress()->seen[1001]==2,
            "forward exit resumes the live VM and the configured setroute alias records a multi-route flag");
        scene::InputState advance;advance.advance=true;
        modal=game.step_frame(0,advance).modal;
        require(modal && modal->selection==1001 && game.act_modal(current(),2,0)==0 &&
            game.act_modal(current(),1,pointer(20,23))==0,"select a seen earlier node from the second chart call");
        constexpr auto word=1000U/32U;
        constexpr auto bit=Word{1}<<(1000U%32U);
        const auto selection=game.runtime()->chart_selection();
        require(selection && selection->slots==graph.slot_capacity() && (selection->enabled[word]&bit)==0,
            "sloton changed the current process selection flags");
        auto fresh_options=options;
        fresh_options.runtime=game.runtime()->fork();
        scene::GameSession fresh(temp.root,fresh_options);
        fresh.set_chart_storage(temp.root/"fresh");
        require(fresh.step_frame(0).wait==scene::Wait::Modal,"new game can enter the chart");
        const auto fresh_run=scene::parse_chart_node(read_file(temp.root/"fresh/chart2/slot1000.dat"),graph).run;
        require((fresh_run.can_select[word]&bit)==0 && fresh_run.move_road[1000]==0 &&
            moved.run.move_road[0]==fresh_run.move_road[0],"new game keeps gate flags and resets only prior roads");
        // The intervening unread dialogue has already stopped read-only skip.
        game.set_skip_active(true);
        temp.text("private/chart1/slot1.dat","invalid checkpoint");
        require(game.act_modal(current(),4,1)==4 && game.variable(0)==1001 && game.act_modal(current(),8,0)==0 &&
            game.state().modal->chart->pending==-1 &&
            game.variable(0)==1001 && game.runtime()->chart_progress()->seen[1001]==2 &&
            game.runtime()->chart_selection()==selection && game.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==1 &&
            game.skip_active(),
            "corrupt node never changes the route, interpreter, or global progress");
        temp.write("private/chart1/slot1.dat",initial);
        require(game.act_modal(current(),1,pointer(20,23))==0 && game.act_modal(current(),4,1)==4 &&
            game.act_modal(current(),8,0)==2 &&
            game.variable(0)==1 && game.variable(1)==0 && (game.runtime()->chart_selection()->enabled[word]&bit)!=0 &&
            game.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==0 && !game.skip_active() &&
            game.step_frame(0).wait==scene::Wait::Dialogue &&
            game.runtime()->chart_progress()->seen[1001]==2,"validated revisit restores PC and locals while global progress survives");

        Model title_code;
        title_code.code.add({8,0x66660005U,0,0xa0000000U,3,0x800005dcU,0x90000063U,0xa000003dU});
        title_code.code.image(4);title_code.code.number(effect,{4,0});title_code.code.present();title_code.code.end();
        temp.write("spt/titlebg.spt",script(title_code));
        temp.write("dwq/red.dwq",asset("tiny_red"));
        auto title_options=options;
        title_options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        title_options.runtime->set_chart_progress(*game.runtime()->chart_progress());
        auto title_seed=std::make_shared<nnn::PreviewStoryState>();
        title_seed->vars[0]=1;title_seed->vars[1500]=77;
        title_options.runtime->set_preview_story(title_seed);
        scene::GameSession title(temp.root,title_options);
        title.set_chart_storage(storage);
        title.start_ui_background("titlebg",static_cast<int>(nnn::RuntimeMode::Title));
        title.step_ui_background({},false);
        const auto title_request=[&]{return title.state().modal->request;};
        temp.text("private/chart1/slot1.dat","invalid checkpoint");
        require(title.open_modal(nnn::RuntimeMode::SelectChart,nnn::RuntimeMode::Omake,true) &&
            title.act_modal(title_request(),2,1)==0 && title.act_modal(title_request(),1,pointer(20,40))==4 &&
            title.act_modal(title_request(),8,0)==0 && title.mode()==static_cast<int>(nnn::RuntimeMode::Title) &&
            title.variable(1500)==99 && title.layers()[4].texture && title.act_modal(title_request(),0,0)==2,
            "failed forward resume preserves the live title VM and returns to the external caller");
        temp.write("private/chart1/slot1.dat",initial);
        title.set_system_parameter(nnn::NNNPARAM_AUTOMODE,1);
        require(title.open_modal(nnn::RuntimeMode::SelectChart,nnn::RuntimeMode::Omake,true) &&
            title.act_modal(title_request(),1,pointer(20,40))==4 && title.act_modal(title_request(),8,0)==5 &&
            title.state().wait==scene::Wait::Running && !title.layers()[4].texture &&
            title.variable(0)==1000 && title.variable(1)==1 && title.variable(1500)==77 &&
            title.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==1 && title.step_frame(0).wait==scene::Wait::Dialogue,
            "validated title forward promotes the current checkpoint and follows the selected successor");
    });
    suite.test("external chart preserves a timed choice until an adjacent branch commits",[]{
        Model model;model.message=true;
        model.code.add({11,command,0x22220006U,1,0,0,3,0,2,250,0});
        model.code.add({4,control,0x55560008U,1});
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000002U,0x9000006fU,0xa000003dU});
        model.code.add({4,control,0x55560008U,2});
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000002U,0x900000deU,0xa000003dU});
        model.code.print(77);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","SelectChartIsDefault 1\n");
        temp.text("init/selectChart.xtx","chartListNumber 1\nbasicChartNumber 1\nslotSizeX 1\nslotSizeY 1\n"
            "slotAreaStartX 0\nslotVarName now\nworkVarName prior\n");
        temp.text("chart/chart1.xtx","1800\n@1 1 20 30 2 Start\n@2 1 30 40 Next\n@3 1 45 42 Earlier\n");
        const std::string names="now\nprior\ncase_result\n";
        Bytes encoded(names.begin(),names.end());
        for(auto& byte:encoded)byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","1\n44\n63\n");
        temp.write("sys/ta_chart_button1_1.dwq",asset("tiny_red"));
        temp.text("private/chart1/slot3.dat","invalid checkpoint");
        auto options=test_options();options.width=128;options.height=96;
        scene::GameSession game(temp.root,options);
        game.set_chart_storage(temp.root/"private");
        const nnn::chart::Graph graph(temp.root,options.width,options.height);
        auto progress=graph.global_defaults();
        require(graph.mark_route(progress,3) && game.runtime()->set_chart_progress(std::move(progress)),
            "earlier node is unlocked");
        const auto open_chart=[&]{return game.open_modal(nnn::RuntimeMode::SelectChart,nnn::RuntimeMode::SelectMessage);};
        const auto act=[&](int action,int value=0){return game.act_modal(game.state().modal->request,action,value);};
        const auto pointer=[](int x,int y){return x*65536+y;};
        require(game.step_frame(0).wait==scene::Wait::Choice && game.step_frame(80).wait==scene::Wait::Choice,
            "reach a partially elapsed timed choice");
        const auto original=game.state();
        const auto backlog_size=game.backlog().size();
        const auto unchanged_choice=[&]{
            const auto& frame=game.step_frame(0);
            return frame.wait==scene::Wait::Choice && frame.selection && frame.selection->serial==3 &&
                frame.selection->options==original.selection->options && frame.selection->auto_select==2 &&
                frame.script==original.script && frame.word==original.word && frame.choice_remaining_ms==170 &&
                game.variable(0)==1 && game.variable(1)==44 && game.variable(2)==63 &&
                game.runtime()->selected_choices(3)==0 && game.backlog().size()==backlog_size;
        };
        require(open_chart() && game.step_frame(300).wait==scene::Wait::Modal && act(0)==2 && unchanged_choice(),
            "cancel returns to the exact choice without advancing its countdown");
        require(open_chart() && act(1,pointer(45,42))==0 && game.state().modal->chart->pending==3 &&
            act(4,1)==4 && act(8)==0 && game.state().modal->chart->pending==-1 && act(0)==2 && unchanged_choice(),
            "a corrupt revisit checkpoint preserves the choice, route variables and timer");
        require(open_chart() && act(1,pointer(30,40))==4 && act(8)==5 &&
            game.state().wait==scene::Wait::Running && game.variable(0)==2 && game.variable(1)==1,
            "a confirmed adjacent node commits the chart route");
        const auto& continued=game.step_frame(0);
        require(continued.wait==scene::Wait::Dialogue && continued.dialogue.message_id==77 &&
            !continued.selection && continued.choice_remaining_ms==0 && game.variable(2)==63 &&
            game.runtime()->selected_choices(3)==0 && game.stats().choices==0,
            "the next VM step skips both old CASE bodies and continues without recording an answer");
    });
    suite.test("menu PLACE2 saves as the active place and resumes after the suspended choice",[]{
        Model model;model.message=true;
        model.code.add({11,command,0x22220006U,1,0,0,3,0,2,250,0});
        model.code.add({4,control,0x55560008U,1});
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000003U,0x9000006fU,0xa000003dU});
        model.code.add({4,control,0x55560008U,2});
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000003U,0x900000deU,0xa000003dU});
        model.code.print(77);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","SelectPlace2IsDefault 1\n");
        temp.text("init/selectPlace2.xtx","placeNumber 2\nselectedPlaceVarName place\nselectFlag 1\n"
            "placeSelectOkVarName1 locked\nplaceSelectOkVarName2 available\n");
        const std::string names="place\nlocked\navailable\ncase_result\n";
        Bytes encoded(names.begin(),names.end());
        for(auto& byte:encoded)byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","9\n0\n1\n63\n");
        scene::GameSession game(temp.root,test_options());
        const auto mode=nnn::RuntimeMode::SelectPlace2;
        const auto caller=nnn::RuntimeMode::SelectMessage;
        const auto open_place=[&]{return game.open_modal(mode,caller);};
        require(game.step_frame(0).wait==scene::Wait::Choice && game.step_frame(80).wait==scene::Wait::Choice &&
            game.menu_extension_enabled(mode) && open_place() && game.place_mode()==mode &&
            game.places()==std::vector<int>{1,2} && game.state().modal->return_mode==caller,
            "PLACE2 can be opened from a choice without registering a script command");
        const auto request=game.state().modal->request;
        require(game.act_modal(request,1,1)==-1 && game.variable(0)==9 && game.modal_savable(),
            "a disabled place cannot commit");
        const auto saved=game.snapshot();
        scene::GameSession restored(temp.root,test_options());
        restored.restore_snapshot(saved);
        require(restored.state().wait==scene::Wait::Place && !restored.state().selection &&
            restored.state().choice_remaining_ms==0 && restored.place_mode()==mode &&
            restored.places()==std::vector<int>{1,2} && restored.variable(0)==9,
            "NS2 restores the active place screen with the selected-place result still unset");
        scene::InputState select;select.choice=2;
        const auto finished=[](scene::GameSession& session,const scene::FrameState& frame){
            return frame.wait==scene::Wait::Dialogue && frame.dialogue.message_id==77 &&
                session.variable(0)==2 && session.variable(3)==63 &&
                session.runtime()->selected_choices(3)==0 && session.stats().choices==0;
        };
        require(finished(restored,restored.step_frame(0,select)),"loaded place commits only the selected place");
        require(game.abort_modal(request,"missing place backdrop")==static_cast<int>(caller) &&
            game.step_frame(0).wait==scene::Wait::Choice && game.state().choice_remaining_ms==170 &&
            game.variable(0)==9 && game.variable(3)==63 && open_place(),
            "aborting a failed live visit restores the caller's choice and timer");
        require(game.act_modal(game.state().modal->request,1,2)==5 && finished(game,game.step_frame(0)),
            "a confirmed live place discards the old CASE without answering it");
    });
    suite.test("decorative visits retain their asset cache and isolate frame and runtime ownership",[]{
        Model menu;menu.code.number(nnn::audio::music,{1,1,100,0,0});menu.code.present(3);menu.code.end();
        TempGame temp(menu);
        temp.write("spt/menu.spt",script(menu));
        temp.write("dwq/red.dwq",asset("tiny_red"));
        const std::string names="var0\nvar1\nvar2\nvar3\nvar4\nscratch\n";
        Bytes encoded(names.begin(),names.end());
        for(auto& byte:encoded)byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","0\n0\n0\n0\n0\n17\n");
        auto options=test_options();options.entry="not-loaded.spt";
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        options.runtime->set_system_parameter(nnn::NNNPARAM_AUTOMODE,0);
        options.runtime->set_system_parameter(nnn::NNNPARAM_MESSAGESPEED,0);
        auto first=scene::GameSession::create_ui_preview(temp.root,options);
        const auto texture=first->ui_texture("red");
        auto second=scene::GameSession::create_ui_preview(temp.root,options,first.get());
        require(second->ui_texture("red")==texture && second->stats().decodes==1,"preview peer decoded the same texture again");

        first->reset_ui_background("menu",13,options.runtime);
        first->set_ui_saved_screen({1,1,{13,31,57}});
        require(first->step_ui_background({},false).wait==scene::Wait::Draw &&
            first->surface().rgb==Bytes({13,31,57}),"saved story screen was not used");
        require(first->stats().audio_events==0 && options.runtime->snapshot_gallery().empty(),
            "silent decoration submitted audio or unlocked a song");
        first->set_ui_variable("scratch",99);
        require(first->named_variable("scratch")==99 && first->text_delay_ms()==50,"old visit state");

        auto next=options.runtime->fork();
        next->set_system_parameter(nnn::NNNPARAM_MESSAGESPEED,1);
        next->set_system_variable(0,19);
        second->reset_ui_background("menu",12,next);
        second->step_ui_background({},false);
        require(first->surface().rgb==Bytes({13,31,57}) && second->surface().rgb==Bytes({0,0,0}),
            "warming a peer mutated the outgoing menu");

        temp.write("spt/menu.spt",Bytes{0}); // Same-root visits reuse the VM's validated program.
        first->reset_ui_background("menu",12,next);
        require(first->runtime()==next && first->mode()==12 && first->named_variable("scratch")==17 &&
            first->variable(200)==19 && first->text_delay_ms()==25,"reused visit retained old locals or parameters");
        first->step_ui_background({},false);
        require(first->surface().rgb==Bytes({0,0,0}),"reused visit retained the saved story screen");
        auto tentative=next->fork();
        const auto before=tentative->preview_state();
        second->reset_ui_background("menu",12,tentative);
        second->step_ui_background({},false);
        tentative->set_system_variable(0,93);
        require(!second->claim_ui_background(next,before) && next->system_variable(0)==19,
            "a speculative write leaked into live progress");
        tentative=next->fork();
        const auto stale=tentative->preview_state();
        second->reset_ui_background("menu",12,tentative);
        second->step_ui_background({},false);
        next->set_message_window(next->message_window()+1);
        require(!second->claim_ui_background(next,stale) && second->runtime()==tentative,
            "a changed auxiliary display setting accepted a stale frame");
        tentative=next->fork();
        second->reset_ui_background("menu",12,tentative);
        second->step_ui_background({},false);
        require(second->claim_ui_background(next,tentative->preview_state()) && second->runtime()==next,
            "an unchanged prepared frame did not rebind to the live parameters");
        first.reset();
        require(second->ui_texture("red")==texture,"closing the first peer discarded the shared cache");

        BehaviorConfig unrelated;
        bool rejected=false;
        try {second->reset_ui_background("menu",12,std::make_shared<nnn::RuntimeContext>(unrelated.root));}
        catch(const std::invalid_argument&) {rejected=true;}
        require(rejected && second->runtime()==next,"different game runtime was accepted");
    });
    suite.test("PC backlog uses the target layout and packs each row at the active voice stride",[]{
        for(const int layout:{0,1,2,4}){
            const int voices=std::max(1,layout);
            scene::pc::Save original;
            original.header.name="SAVEDATA";
            original.vars.resize(1024);
            original.thumbnail={1,1,{0x102030}};
            auto& log=original.log.emplace();
            log.layout=layout==0?scene::pc::LogLayout::Legacy:scene::pc::LogLayout::MultiVoice;
            log.voice_count=voices;
            for(int row=0;row<3;++row){
                auto& entry=log.entries.emplace_back();
                entry.text="line "+std::to_string(row);
                entry.color=0x112233U+static_cast<unsigned>(row);
                for(int voice=0;voice<voices;++voice)entry.voices[static_cast<std::size_t>(voice)]=
                    "voice"+std::to_string(row)+"_"+std::to_string(voice);
            }
            const auto restored=scene::pc::parse_save(scene::pc::write_save(original));
            require(restored.log && restored.log->layout==log.layout && restored.log->voice_count==voices &&
                    restored.log->entries.size()==3 && restored.log->tail==2,"PC LOG header or tail");
            for(std::size_t row=0;row<log.entries.size();++row){
                const auto& a=log.entries[row];const auto& b=restored.log->entries[row];
                require(a.text==b.text && a.color==b.color && a.voices==b.voices,"PC LOG row or voice stride");
            }
        }
    });
    suite.test("foreground END restarts control, EXIT ends at the title",[]{
        Model root;root.message=true;root.strings={"child"};root.code.print(1);
        root.code.add({5,control,0x5556000aU,0,0});root.code.print(2);root.code.end();
        Model child;child.code.end();
        TempGame temp(root);temp.write("spt/child.spt",script(child));
        scene::GameSession restarting(temp.root,test_options());
        require(restarting.step_frame(0).dialogue.message_id==1,"control opening");
        scene::InputState advance;advance.advance=true;
        const auto& restarted=restarting.step_frame(0,advance);
        require(restarted.wait==scene::Wait::Dialogue && restarted.end_reason==scene::EndReason::None &&
                restarted.dialogue.message_id==1 && restarted.dialogue.sequence==2,"child END did not restart control");

        Model exit;exit.message=true;exit.code.print(1);exit.code.add({3,control,0x5556000bU});exit.code.end();
        TempGame ending(exit);scene::GameSession finished(ending.root,test_options());
        require(finished.step_frame(0).wait==scene::Wait::Dialogue,"ending opening");
        finished.runtime()->set_system_variable(26,1);
        finished.runtime()->set_skip_active(true);
        const auto& last=finished.step_frame(0,advance);
        require(last.wait==scene::Wait::Ended && last.end_reason==scene::EndReason::Exit &&
                last.word==41 && finished.runtime()->mode()==static_cast<nnn::Value>(nnn::RuntimeMode::Title) &&
                finished.runtime()->system_variable(26)==1 && !finished.runtime()->skip_active(),"EXIT lost its reason or progress");
    });
    suite.test("PC chart checkpoints preserve status and exact padded RLE sections",[]{
        Model model;model.code.end();
        TempGame temp(model);
        temp.text("init/selectchart.xtx","chartBlockSize 319\n");
        temp.text("chart/chart1.xtx","1800\n@1 1 60 100 Node\n");
        const nnn::chart::Graph graph(temp.root,1280,720);

        scene::ChartNodeSave saved;
        saved.status.game_mode=static_cast<int>(nnn::RuntimeMode::SelectChart);
        saved.status.saved_at.year=2026;
        saved.status.vm[0].pc=87;
        saved.status.bgm_number=5;
        saved.status.guid[15]=0xf1;
        saved.status.log_messages[3]="Raw log";
        saved.vars[0]=INT32_MIN;
        saved.vars[200]=123;
        saved.vars[999]=-2;
        saved.run=graph.run_defaults();
        saved.run.move_road.back()=7;
        saved.run.can_select[1]=0x80000000U;

        constexpr std::size_t status_size=8112,legacy_status_size=7088;
        const Bytes rle{
            28,0,0,0, 0,0,0,0x80, 0,0,0,0,199,0,0,0, 123,0,0,0,
            0,0,0,0,0x1e,3,0,0, 0xfe,0xff,0xff,0xff,
            5,0,0,0, 0,255,0,64,7,
            20,0,0,0, 0xff,0xff,0xff,0xff,1,0,0,0, 0,0,0,0x80, 0xff,0xff,0xff,0xff,10,0,0,0};
        const auto bytes=scene::write_chart_node(saved,graph);
        require(bytes.size()==status_size+rle.size() && std::equal(rle.begin(),rle.end(),bytes.begin()+status_size),
            "checkpoint byte lengths, RLE markers or 255-byte split differ");
        const auto loaded=scene::parse_chart_node(bytes,graph);
        require(loaded.status.game_mode==saved.status.game_mode && loaded.status.saved_at.year==2026 &&
            loaded.status.vm[0].pc==87 && loaded.status.bgm_number==5 && loaded.status.guid[15]==0xf1 &&
            loaded.status.log_messages[3]=="Raw log" && loaded.vars==saved.vars &&
            loaded.run.move_road==saved.run.move_road && loaded.run.can_select==saved.run.can_select,
            "checkpoint lost status, variables or run flags");

        auto legacy=bytes;
        legacy.erase(legacy.begin()+legacy_status_size,legacy.begin()+status_size);
        le32(legacy,0,legacy_status_size);
        const auto older=scene::parse_chart_node(legacy,graph);
        require(older.status.log_messages[3].empty() && older.vars==saved.vars &&
            older.run.move_road==saved.run.move_road,"legacy checkpoint status width");

        const auto rejected=[&](const Bytes& invalid) {
            try { (void)scene::parse_chart_node(invalid,graph); }
            catch (const std::runtime_error&) { return true; }
            return false;
        };
        auto invalid=bytes;
        invalid[4]=1;
        require(rejected(invalid),"non-status block code accepted");
        invalid=bytes;le32(invalid,status_size,27);
        require(rejected(invalid),"non-word extent accepted");
        constexpr std::size_t road_data=status_size+4+28+4;
        invalid=bytes;invalid[road_data+1]=0;
        require(rejected(invalid),"zero-length road run accepted");
        invalid=bytes;invalid[road_data+1]=254;
        require(rejected(invalid),"incomplete decoded road section accepted");
        invalid=bytes;invalid[road_data+3]=65;
        require(rejected(invalid),"oversized decoded road section accepted");
        invalid=bytes;invalid.pop_back();
        require(rejected(invalid),"truncated selection mask accepted");
        invalid=bytes;invalid.push_back(0);
        require(rejected(invalid),"trailing bytes accepted");
    });
    suite.test("script message cursors survive saves without changing the configured cursor",[]{
        Model model;model.message=true;model.code.print(1);
        model.code.number(0x33330056U,{2});model.code.print(2);
        model.code.number(0x33330056U,{0});model.code.print(3);model.code.end();
        TempGame temp(model);
        temp.write("game.exe",executable_save_fixture(32,32,0,scene::pc::preview_status_bytes));
        Model background;background.code.number(0x33330056U,{3});background.code.present(10);background.code.end();
        temp.write("spt/cursor_back.spt",script(background));
        Model quiet;quiet.code.present(10);quiet.code.end();
        temp.write("spt/quiet_back.spt",script(quiet));
        scene::GameSession game(temp.root,initialization_options());
        require(game.step_frame(0).script_cursor==0,"fresh story cursor must start at zero");
        const auto legacy=game.snapshot();
        require(legacy[4]==9,"zero cursor unnecessarily upgraded the ordinary snapshot");
        const auto configured=game.runtime()->cursor_variants();
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0,advance).script_cursor==2 && game.runtime()->cursor_variants()==configured,
            "CURSORNUMBER changed the configured cursor or was not delivered in the frame");
        const auto saved=game.snapshot(),pc=game.export_pc_save();
        require(saved[4]==11 && scene::pc::parse_save(pc).status.cursor_number==2,"saved cursor state is missing");
        require(game.step_frame(0,advance).script_cursor==0,"CURSORNUMBER zero did not reset the script cursor");
        game.restore_snapshot(saved);
        require(game.state().script_cursor==2,"native snapshot lost the script cursor");
        game.restore_snapshot(legacy);
        require(game.state().script_cursor==0,"old snapshot inherited a later script cursor");
        auto pc_state=scene::pc::parse_save(pc);pc_state.status.cursor_number=1;
        pc_state.status_bytes=scene::pc::preview_status_bytes;
        pc_state.status.log_messages[0]="PC save preview";
        pc_state.effects[7].count=42;
        pc_state.effects[7].previous_effect=36;
        pc_state.effects[7].padding=57;
        const auto pc_with_preview=scene::pc::write_save(pc_state);
        game.restore_pc_save(pc_with_preview);
        const auto pc_roundtrip=scene::pc::parse_save(game.export_pc_save());
        require(game.state().script_cursor==1 && pc_roundtrip.status.cursor_number==1 &&
            pc_roundtrip.status_bytes==scene::pc::preview_status_bytes &&
            pc_roundtrip.status.log_messages[0]=="PC save preview" && !pc_roundtrip.effects[7].flag &&
            pc_roundtrip.effects[7].count==42 && pc_roundtrip.effects[7].previous_effect==36 &&
            pc_roundtrip.effects[7].padding==57,
            "PC status width, cursor, preview and disabled layer must survive resaving");
        auto without_analysis=initialization_options();
        without_analysis.analyze_executable=false;
        std::filesystem::remove(temp.root/"init/emberfall-system.cfg");
        manually_resolve_fixture_ext(temp,without_analysis);
        scene::GameSession file_only(temp.root,without_analysis);
        file_only.restore_pc_save(pc_with_preview);
        const auto classic=scene::pc::parse_save(file_only.export_pc_save());
        require(classic.status_bytes==scene::pc::classic_status_bytes && classic.status.cursor_number==1,
            "importing an 8112-byte status changed the fallback or lost the restored cursor");
        scene::GameSession fresh(temp.root,initialization_options());
        require(fresh.step_frame(0).script_cursor==0,"new story inherited a previous cursor");
        auto options=initialization_options();options.runtime=game.runtime();
        auto preview=scene::GameSession::create_ui_preview(temp.root,options);
        preview->start_ui_background("cursor_back",12);
        require(preview->step_ui_background({},false).script_cursor==3 && game.state().script_cursor==1,
            "decorative cursor escaped into the persistent story");
        preview->reset_ui_background("quiet_back",12,game.runtime());
        require(preview->step_ui_background({},false).script_cursor==0,"reused preview retained the previous script cursor");
    });
    suite.test("PC effect records preserve omitted arguments and explicit transparency",[]{
        const std::vector<std::pair<Word,std::vector<Word>>> cases{
            {2,{20,30}},{8,{20}},{9,{20}},{9,{20,50,100,0,0,1}},
            {10,{20,30}},{11,{20,30}},{17,{20}},{52,{}},{54,{20,30}},
            {61,{320,1,0,0,320,60,0,0,bits(-320),0,0}},{61,{}},
            {65,{20}},{66,{}},{73,{}},{94,{99999,1,bits(-1),1}},
            {99,{20,10,bits(-10),bits(-30),10,bits(-10),bits(-30)}},
            {99,{20,10,bits(-10),bits(-30),10,bits(-10),bits(-30),0}},
            {100,{20}}
        };
        for (const auto& [number,arguments]:cases) {
            Model model;model.message=true;
            model.code.image(0,1);model.code.image(8,3);
            std::vector<Word> command{8,number};command.insert(command.end(),arguments.begin(),arguments.end());
            model.code.number(effect,command);model.code.print(1);model.code.end();
            TempGame temp(model);temp.write("dwq/red.dwq",asset("tiny_red"));temp.write("dwq/alpha.dwq",asset("tiny_alpha"));
            auto options=test_options();if(number==94){options.width=4;options.height=4;}
            scene::GameSession game(temp.root,options);
            require(game.step_frame(0).wait==scene::Wait::Dialogue,"effect fixture did not reach its message");
            game.step_frame(100);
            const auto before=game.surface().rgb;
            const auto saved=game.export_pc_save();
            const auto effect_state=scene::pc::parse_save(saved).effects[8];
            if (number==94) require(effect_state.parameters[14]==1 && effect_state.parameters[15]==-1,
                "scroll displacement is missing from the PC effect work fields");
            if (number==99) require(effect_state.parameters[7]==(arguments.size()>7?0:1),
                "color adjustment lost the default or explicit alpha flag");
            if (number==61) require(effect_state.parameters[11]==100 && effect_state.parameters[12]==100 &&
                effect_state.parameters[23]==100 && effect_state.parameters[24]==100 &&
                effect_state.parameters[25]==100 && effect_state.parameters[26]==100,
                "special movement lost its default opacity or scale");
            game.restore_pc_save(saved);
            require(game.surface().rgb==before,"PC effect restore changed pixels for effect "+std::to_string(number));
            const auto repeated=scene::pc::parse_save(game.export_pc_save()).effects[8];
            require(repeated.parameters==effect_state.parameters && repeated.count==effect_state.count,
                "re-saving changed the effective effect parameters or animation position");
        }
    });
    suite.test("PC MOVE restores its independent duration and exports the current rectangle",[]{
        Model model;model.message=true;model.code.image(8,2);
        model.code.number(effect,{8,52,500});model.code.print(1);model.code.end();
        TempGame temp(model);temp.write("dwq/green.dwq",asset("tiny_green"));
        auto options=test_options();options.width=8;
        scene::GameSession game(temp.root,options);game.step_frame(0);
        auto saved=scene::pc::parse_save(game.export_pc_save());
        auto& movement=saved.effects[8];
        movement.count=212;movement.count_max=500;movement.parameters[0]=20;
        movement.src=movement.src_from=movement.src_to={0,0,1,1};
        movement.dst_from={0,0,1,1};movement.dst_to={5,0,1,1};movement.dst={2,0,1,1};
        game.restore_pc_save(scene::pc::write_save(saved));
        Bytes expected(8*3,0);expected[2*3+1]=255;
        require(game.surface().rgb==expected,"PC MOVE jumped to its endpoint after load");
        const auto mid=scene::pc::parse_save(game.export_pc_save()).effects[8];
        require(mid.count==212 && mid.count_max==500 && mid.dst.left==2,
            "PC MOVE re-save lost the current position or independent duration");
        game.step_frame(288*game.frame_ms());
        expected.assign(8*3,0);expected[5*3+1]=255;
        require(game.surface().rgb==expected && game.layers()[8].effect==0,
            "PC MOVE did not finish after its remaining 288 frames");
    });
    suite.test("PC slot loading is atomic and both slot formats preserve global progress",[]{
        Model model;model.message=true;model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);
        std::string initial;
        for(unsigned i=0;i<=205;++i)initial+=(i==205?"3\n":"0\n");
        temp.text("spt/varinitdata.xtx",initial);
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
        const auto good=game.export_pc_save(),native=game.snapshot();
        const auto with_picture=game.export_pc_save({0xff123456U,0xffabcdefU},2,1);
        const auto picture=scene::GameSession::inspect_pc_save(with_picture,512U*512U);
        require(!picture.pixels.empty() && picture.pixels.front()==0xff123456U && picture.pixels.back()==0xffabcdefU &&
            scene::GameSession::inspect_pc_save(with_picture,0).pixels.empty(),"PC slot stores the supplied composited image");
        game.runtime()->set_system_variable(5,17);
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0,advance).dialogue.message_id==2,"second dialogue");
        const auto prior=game.snapshot();
        auto damaged=good;le32(damaged,32,0x7fffffffU);
        bool rejected=false;
        try{game.restore_pc_save(damaged);}catch(const std::runtime_error&){rejected=true;}
        require(rejected && game.snapshot()==prior && game.variable(205)==17,"damaged PC block committed");
        game.restore_pc_save(good);
        require(game.state().wait==scene::Wait::Dialogue && game.state().dialogue.message_id==1 &&
                game.variable(205)==17,"PC slot overwrote global progress or lost its dialogue");
        game.restore_snapshot(native);
        require(game.variable(205)==17,"native slot overwrote global progress");
        scene::GameSession replay(temp.root,test_options());
        replay.seed_legacy_replay_variables();
        require(replay.variable(205)==3 && game.variable(205)==17,"legacy replay did not isolate its initial variables");
        auto current=scene::pc::parse_save(good);
        require(current.log && current.log->voice_count==1,"one-voice PC fixture");
        current.log->layout=scene::pc::LogLayout::MultiVoice;
        game.restore_pc_save(scene::pc::write_save(current));
        replay.restore_snapshot(game.snapshot());
        const auto exported=scene::pc::parse_save(replay.export_pc_save());
        require(exported.log && exported.log->layout==scene::pc::LogLayout::MultiVoice && exported.log->voice_count==1,
            "native snapshot forgot the imported single-voice layout");
    });
    suite.test("classic Windows slots preserve the layer layout and both dialogue rows",[]{
        Model model;model.message=true;model.message_text="Reader\r\n\"Second row\"";
        model.code.number(effect,{14,54,0,100,150,200});
        model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.write("spt/var.fxf",{0x8e,0xf5});
        scene::GameSession game(temp.root,initialization_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
        const auto initial=game.state().dialogue.display_bytes;
        auto compact=game.export_pc_save({0xff123456U},1,1);
        const auto loaded=scene::pc::parse_save(compact);
        require(loaded.layer_records==16 && loaded.message_width==256 && !loaded.log &&
                loaded.info.extension_count==0,"classic project wrote the expanded save layout");
        require(loaded.effects[14].flag==1 && loaded.effects[14].command==54 && !loaded.effects[16].flag,
                "compact layer records did not map to the same renderer slots");
        require(loaded.messages[0]=="Reader" && loaded.messages[1]=="\"Second row\"",
                "compact message rows use the wrong stride");
        const auto preview=scene::GameSession::inspect_pc_save(compact,512U*512U);
        require(preview.summary=="\"Second row\"" && !preview.pixels.empty() && preview.pixels.front()==0xff123456U,
                "compact PC slot could not be listed");
        game.restore_pc_save(compact);
        require(game.state().dialogue.display_bytes==initial &&
                game.surface().rgb==Bytes{100,150,200},"compact PC slot lost a message or layer");

        // The two layer blocks must have the same record count.
        const std::size_t filenames_offset=32+64+7088+48+preview.pixels.size()*4+4128+16416;
        compact.insert(compact.begin()+static_cast<std::ptrdiff_t>(filenames_offset+4128),4096,0);
        le32(compact,filenames_offset,8224);
        bool rejected=false;
        try{(void)scene::pc::parse_save(compact);}catch(const std::runtime_error&){rejected=true;}
        require(rejected,"mismatched layer blocks were accepted");
    });
    suite.test("PC automatic comments follow message layout without changing saved dialogue",[]{
        struct Case { const char* config;const char* text;Word operation;const char* expected; };
        const Case cases[]{
            {"nameFlag 1\nautoNameWindowFlag 1\n","Alice\r\n#RFirst#[5furst]#W\r\nSecond",0x22220001U,"First Second"},
            {"nameFlag 1\nautoNameWindowFlag 1\n","Narration\r\nSecond",0x22220001U,"Narration Second"},
            {"nameFlag 0\nautoNameWindowFlag 1\n","Alice\r\nFirst",0x22220001U,"Alice First"},
            {"nameFlag 1\nautoNameWindowFlag 0\n","Unlisted\r\nFirst",0x22220001U,"First"},
            {"nameFlag 1\nautoNameWindowFlag 1\n","Alice\r\nFirst",0x22220002U,"Alice First"},
            {"nameFlag 1\nautoNameWindowFlag 1\n","Alice",0x22220001U," "},
            {"nameFlag 0\nautoNameWindowFlag 0\n","#R#c",0x22220001U," "}
        };
        for (const auto status_size:{scene::pc::classic_status_bytes,scene::pc::preview_status_bytes})
            for (const auto& sample:cases) {
                Model model;model.message=true;model.message_text=sample.text;
                model.code.add({6,command,sample.operation,0,1,0});model.code.end();
                TempGame temp(model);
                temp.text("init/game.xtx","codeByte 1\n");
                temp.text("init/printmessage.xtx",sample.config);
                temp.text("spt/namecol.xtx","Alice 255 255 255\n");
                auto options=test_options();
                auto layout=std::make_shared<scene::pc::DirectorySaveLayout>(*options.save_layout);
                layout->files.status_bytes=status_size;options.save_layout=layout;
                scene::GameSession game(temp.root,options);
                const auto before=game.step_frame(0);
                require(before.wait==scene::Wait::Dialogue,"summary fixture did not reach dialogue");
                const auto bytes=game.export_pc_save();
                const auto parsed=scene::pc::parse_save(bytes);
                require(parsed.status_bytes==status_size && parsed.status.large_comments[0]==sample.expected &&
                    parsed.status.large_comments[1].empty() && parsed.status.mini_comment.empty() &&
                    scene::GameSession::inspect_pc_save(bytes,0).summary==sample.expected,
                    "automatic comment did not follow original name/layout policy");
                require(parsed.status.message_sub_mode==static_cast<int>(sample.operation) &&
                    parsed.messages[0]==std::string(sample.text).substr(0,std::string(sample.text).find('\r')) &&
                    game.state().word==before.word && game.state().dialogue.display_bytes==before.dialogue.display_bytes,
                    "automatic comment changed live or serialized dialogue");
                scene::GameSession restored(temp.root,options);restored.restore_pc_save(bytes);
                require(restored.state().word==before.word &&
                    restored.state().dialogue.display_bytes==before.dialogue.display_bytes,
                    "automatic comment changed PC restore position or text");
            }
    });
    suite.test("PC automatic comments expand names and preserve APPEND body",[]{
        Model model;model.extra_messages={"Alice\r\nHello #L"," there"};
        model.code.print(1);model.code.add({6,command,0x22220003U,1,2,0});model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\n");
        temp.text("init/printmessage.xtx","nameFlag 1\nautoNameWindowFlag 1\n");
        temp.text("spt/namecol.xtx","Alice 255 255 255\n");
        auto options=test_options();options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        require(options.runtime->set_system_name("Reader",std::nullopt),"summary name fixture");
        scene::GameSession game(temp.root,options);
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"summary PRINT did not start");
        require(scene::pc::parse_save(game.export_pc_save()).status.large_comments[0]=="Hello Reader",
            "automatic comment did not use expanded display text");
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0,advance).dialogue.display_bytes=="Alice\r\nHello Reader there",
            "summary APPEND fixture did not keep its PRINT layout");
        const auto parsed=scene::pc::parse_save(game.export_pc_save());
        require(parsed.status.large_comments[0]=="Hello Reader there" && parsed.messages[0]=="Alice" &&
            parsed.messages[1]=="Hello Reader there","automatic comment omitted or rewrote APPEND body");
    });
    suite.test("PC preview keeps original comments before joining uncommented MESSAGE rows",[]{
        Model model;model.message=true;model.message_text="Alice\r\nFirst\r\nSecond";
        model.code.print(1);model.code.end();TempGame temp(model);
        scene::GameSession game(temp.root,test_options());game.step_frame(0);
        auto saved=scene::pc::parse_save(game.export_pc_save());
        saved.status.large_comments={"Original PC note","Second note","",""};
        require(scene::GameSession::inspect_pc_save(scene::pc::write_save(saved),0).summary==
            "Original PC note\nSecond note","automatic text replaced an existing PC note");
        saved.status.large_comments={};
        require(scene::GameSession::inspect_pc_save(scene::pc::write_save(saved),0).summary==
            "Alice First Second","empty-note fallback returned only the name");
        saved.status.game_mode=static_cast<int>(nnn::RuntimeMode::SelectMessage);
        saved.status.select_count=2;saved.status.select_add_count=0;
        saved.messages[0]="First choice";saved.messages[1]="Second choice";saved.messages[2]="Inactive tail";
        require(scene::GameSession::inspect_pc_save(scene::pc::write_save(saved),0).summary==
            "First choice Second choice","choice preview read inactive MESSAGE rows");
        saved.status.game_mode=51;
        require(scene::GameSession::inspect_pc_save(scene::pc::write_save(saved),0).summary.empty(),
            "a non-message mode used its retained MESSAGE buffer as current text");
        saved.status.large_comments[0]="Original panel note";
        require(scene::GameSession::inspect_pc_save(scene::pc::write_save(saved),0).summary=="Original panel note",
            "non-message mode lost an existing PC note");
    });
    suite.test("PC executable selects first-save layer records for a classic game",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame temp(model);
        const auto cache=temp.root/"init/emberfall-system.cfg";
        temp.write("spt/var.fxf",{0x8e,0xf5});
        scene::GameSession first(temp.root,initialization_options());
        require(first.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
        const auto fallback=first.export_pc_save();
        require(scene::pc::parse_save(fallback).layer_records==16,"missing executable changed the fallback");

        temp.write("translated.EXE",executable_save_fixture(32,32));
        temp.write("setup.exe",Bytes(80,0));
        scene::GameSession cached_fallback(temp.root,initialization_options());
        require(cached_fallback.pc_save_layout().layer_records==16 && std::filesystem::remove(cache),
            "the first launch without an EXE did not cache its result under init");
        scene::GameSession translated(temp.root,initialization_options());
        require(translated.step_frame(0).wait==scene::Wait::Dialogue,"translated game did not start");
        const auto expanded=translated.export_pc_save();
        const auto saved=scene::pc::parse_save(expanded);
        require(saved.layer_records==32 && saved.message_width==256 && !saved.log,
            "executable layer count changed other classic save fields");
        using LayoutSource=scene::GameSession::PcSaveLayout::Source;
        const auto layout=translated.pc_save_layout();
        require(layout.source==LayoutSource::Executable && layout.render_layers==16 && layout.layer_limit==16 &&
            layout.layer_records==saved.layer_records && layout.message_width==saved.message_width &&
            !layout.loaded_message_width,"save layout diagnostics did not match the executable-selected slot");
        auto with_active_layer=saved;
        with_active_layer.effects[16].flag=1;
        with_active_layer.effects[16].picture=-1;
        with_active_layer.effects[16].command=54;
        const auto active_layer_save=scene::pc::write_save(with_active_layer);
        const auto before=translated.snapshot();
        bool rejected=false;
        try { translated.restore_pc_save(active_layer_save); }
        catch (const std::runtime_error& e) { rejected=std::string_view(e.what()).find("layer 17")!=std::string_view::npos; }
        require(rejected && translated.snapshot()==before,"restoring a classic slot discarded an active upper layer");
        translated.restore_pc_save(fallback);
        require(scene::pc::parse_save(translated.export_pc_save()).layer_records==32,
            "loading an earlier slot overrode the executable layout");

        temp.write("original.exe",executable_save_fixture(16,16));
        require(!scene::pc::executable_save_layout(temp.root).layer_records,"conflicting executables chose a layout");
        temp.write("translated.EXE",executable_save_fixture(32,16));
        require(!scene::pc::executable_save_layout(temp.root).layer_records,"inconsistent block sizes chose a layout");
        auto file_options=initialization_options();
        file_options.analyze_executable=false;
        scene::GameSession cached_exe(temp.root,file_options);
        require(cached_exe.pc_save_layout().layer_records==32 && std::filesystem::remove(cache),
            "a valid cached EXE result did not take priority over the current switch");
        scene::GameSession file_only(temp.root,file_options);
        require(file_only.step_frame(0).wait==scene::Wait::Dialogue &&
            file_only.pc_save_layout().source==LayoutSource::GameFiles &&
            scene::pc::parse_save(file_only.export_pc_save()).layer_records==16,
            "disabled executable analysis did not use the game files for the first save");
        file_only.restore_pc_save(expanded);
        require(file_only.pc_save_layout().source==LayoutSource::GameFiles &&
            file_only.pc_save_layout().loaded_message_width==saved.message_width &&
            scene::pc::parse_save(file_only.export_pc_save()).layer_records==16,
            "an imported 32-slot save overrode the configured 16-slot fallback");
        file_only.restore_pc_save(fallback);
        require(scene::pc::parse_save(file_only.export_pc_save()).layer_records==16,
            "restoring a second save enabled the executable override");

        std::filesystem::remove(cache);
        scene::GameSession conflict(temp.root,initialization_options());
        require(conflict.step_frame(0).wait==scene::Wait::Dialogue &&
            scene::pc::parse_save(conflict.export_pc_save()).layer_records==16,"conflict did not use the fallback");
        conflict.restore_pc_save(expanded);
        require(scene::pc::parse_save(conflict.export_pc_save()).layer_records==16,
            "an imported 32-slot save overrode the fallback after conflicting executables");

        temp.text("init/game.xtx","layerExpand 32\n");
        std::filesystem::remove(cache);
        manually_resolve_fixture_ext(temp,initialization_options());
        scene::GameSession full(temp.root,initialization_options());
        full.restore_pc_save(active_layer_save);
        require(scene::pc::parse_save(full.export_pc_save()).effects[16].flag,
            "expanded game lost an active layer that fits its configuration");
    });
    suite.test("PC FACE and CUTIN retain the active message across both save formats",[]{
        Model model;model.message=true;model.message_text="Alice\r\nFirst\r\nSecond";
        model.code.number(0x33330064U,{2,2}); // FACE
        model.code.number(0x33330065U,{2|(2U<<16U)}); // MUSTFACE on the right
        model.code.number(0x3333001bU,{1,1}); // Hide the message window, not FACE.
        model.code.print(1);
        model.code.number(0x33330065U,{0});
        model.code.number(0x3333005bU,{1});
        model.code.add({6,command,0x22220001U,0,2,1});
        model.code.number(0x3333005cU,{1});
        model.code.add({6,command,0x22220003U,0,3,2});
        model.code.number(0x3333005bU,{0});
        model.code.print(4);
        model.code.end();
        TempGame temp(model);temp.write("fixture.exe",executable_save_fixture(32,32));
        temp.text("init/game.xtx","facePrintMode 2\nuseCutinFlag 1\n");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        temp.text("init/face.xtx","facePrintNumber 2\nprintX2 220\nface2TypeNumber 2\nface2Type2animePattern 3\n");
        temp.text("spt/facelist.xtx","dummy,Dummy\naa,Alice\nbb,Bob\n");
        temp.text("spt/cutinChara.xtx","dummy none 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"
            "Alice none 100 200 2 30 1 8 7 25 50 75 80 3 0 0\n"
            "Alice none 300 100 0 20 -2 3 4 0 0 0 0 0 0 0\n");
        scene::GameSession game(temp.root,initialization_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"FACE did not reach the first line");
        auto visuals=game.dialogue_visuals();
        require(!game.state().dialogue.window_visible && visuals.portrait_depth==2 && visuals.portraits.size()==1 &&
            visuals.portraits[0].image=="sys/ta_sys_face2__2" && visuals.portraits[0].x==220 &&
            visuals.portraits[0].frames==3,"forced face, pinned side, or expression atlas differs");
        const auto face_save=game.export_pc_save();
        const auto face_blocks=scene::pc::parse_save(face_save);
        require(face_blocks.extensions.size()==1 && face_blocks.extensions[0].size()==1024 &&
            face_blocks.extensions[0][2*4]==2 && face_blocks.extensions[0][252*4]==2,
            "FACE EXT did not write original word positions");
        game.restore_pc_save(face_save);
        require(game.dialogue_visuals().portraits.at(0).image=="sys/ta_sys_face2__2","FACE EXT did not restore the atlas");
        scene::InputState advance;advance.advance=true;
        game.step_frame(0,advance);
        visuals=game.dialogue_visuals();
        require(visuals.cutin && visuals.portraits.empty() && visuals.rows.size()==2 &&
            visuals.rows[0].x==100 && visuals.rows[0].window_rows==2 && visuals.rows[0].window_color==0xcc19324bU &&
            visuals.rows[1].x==102 && visuals.rows[1].y==230 && visuals.rows[1].font_delta==3 &&
            game.state().dialogue.display_bytes=="First\r\nSecond","CUTIN did not apply the row style and suppress the speaker row");
        const auto cutin_save=game.export_pc_save();
        const auto cutin_blocks=scene::pc::parse_save(cutin_save);
        require(cutin_blocks.status.large_comments[0]=="First Second" &&
            cutin_blocks.cutin && (*cutin_blocks.cutin)[0]==1 && (*cutin_blocks.cutin)[1]==2 &&
            cutin_blocks.cutin->back()==1 && cutin_blocks.messages[0]=="First","CUTIN mode or row words were not written");
        const auto snapshot=game.snapshot();
        nnn::snapshot::Reader inspected(snapshot);
        scene::GameSession::inspect_snapshot(inspected);
        require(inspected.remaining()==0,"snapshot inspection missed optional runtime data");
        game.restore_pc_save(cutin_save);
        require(game.dialogue_visuals().rows.at(0).window_rows==2,"PC CUTIN did not restore the group");
        game.step_frame(0,advance);
        visuals=game.dialogue_visuals();
        require(visuals.rows.size()==4 && visuals.rows[2].window_image=="sys/ta_cutinwindow2" &&
            game.append_prefix()=="First\r\nSecond","CUTIN APPEND lost the previous group or image window");
        require(scene::pc::parse_save(game.export_pc_save()).status.large_comments[0]=="First Second First Second",
            "CUTIN APPEND summary removed an already prepared body row");
        game.step_frame(0,advance);
        visuals=game.dialogue_visuals();
        require(!visuals.cutin && visuals.portraits.size()==2 &&
            visuals.portraits[0].image=="sys/ta_sys_face1" && visuals.portraits[1].image=="sys/ta_sys_face2__2",
            "ordinary PRINT did not restore the speaker and fixed side");
        game.restore_snapshot(snapshot);
        require(game.dialogue_visuals().rows.at(0).window_rows==2 &&
            game.step_frame(0,advance).dialogue.display_bytes=="First\r\nSecond\r\nFirst\r\nSecond",
            "native snapshot lost the CUTIN state needed for APPEND");
    });
    suite.test("PC OMAKECLASS restores available status layers in registration order",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","useExtClass 1\nprintStatusIsDefault 1\nprintPartyIsDefault 1\n");
        const std::string names="place\nhp\nvisible\nmember\n";
        Bytes encoded(names.begin(),names.end());
        for (auto& byte:encoded) byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        temp.text("spt/varinitdata.xtx","1\n20\n1\n1\n");
        const std::string controls="setNumber 1\ncontrolVarName1 place\n";
        temp.text("init/printStatus.xtx",controls+"set1_1VarName hp\n");
        temp.text("init/printParty.xtx",controls);
        temp.text("init/faceStatusList.xtx","statusPrintVarName visible\nstatus1PlayerVarName member\n"
            "suujiNumber 1\ndata1_1VarName hp\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"OMAKECLASS fixture did not reach a savable screen");
        using Mode=nnn::RuntimeMode;
        require(game.status_overlays(Mode::PrintMessage).empty(),"an empty attachment table added a layer");
        auto saved=scene::pc::parse_save(game.export_pc_save());
        require(saved.omake.has_value(),"useExtClass did not write OMAKECLASS");
        const auto base=static_cast<std::size_t>(Mode::PrintMessage)*scene::pc::omake_slots;
        (*saved.omake)[base]=static_cast<int>(Mode::PrintParty)*256+4;
        (*saved.omake)[base+1]=98*256+6;
        (*saved.omake)[base+2]=static_cast<int>(Mode::PrintStatus)*256+6;
        const auto title=static_cast<std::size_t>(Mode::Title)*scene::pc::omake_slots;
        (*saved.omake)[title]=static_cast<int>(Mode::PrintStatus)*256+2;
        game.restore_pc_save(scene::pc::write_save(saved));
        const auto overlays=game.status_overlays(Mode::PrintMessage);
        require(overlays.size()==2 && overlays[0].mode==Mode::PrintParty && overlays[1].mode==Mode::PrintStatus &&
            game.status_overlays(Mode::Title).empty() && !game.state().modal,
            "attached class order or the calculate-only flag differs");
        const auto snapshot=game.snapshot();
        game.restore_snapshot(snapshot);
        require(scene::pc::parse_save(game.export_pc_save()).omake==saved.omake,
            "OMAKECLASS registrations were lost across a native snapshot");
    });
    suite.test("PC MESSAGE writes the executable stride or the renderer fallback",[]{
        Model model;model.message=true;model.message_text="Reader\r\n\"Second row\"";
        model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 32\n");
        const auto cache=temp.root/"init/emberfall-system.cfg";
        constexpr std::array<std::pair<Word,std::size_t>,3> layouts{{{8224,128},{16416,256},{65568,1024}}};
        Bytes compact;
        for (const auto& [block_size,width]:layouts) {
            std::filesystem::remove(cache);
            temp.write("game.exe",executable_save_fixture(32,32,block_size));
            scene::GameSession game(temp.root,initialization_options());
            require(game.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
            const auto layout=game.pc_save_layout();
            require(layout.render_layers==32 && layout.layer_records==32 && layout.message_width==width,
                "the executable MESSAGE layout was inferred from the layer count");
            const auto bytes=game.export_pc_save();
            const auto written=scene::pc::parse_save(bytes);
            require(written.layer_records==32 && written.message_width==width &&
                written.messages[0]=="Reader" && written.messages[1]=="\"Second row\"",
                "the save did not use the selected MESSAGE stride");
            game.restore_pc_save(bytes);
            require(game.state().dialogue.display_bytes==model.message_text,"restoring the slot lost its dialogue rows");
            if (width==256) compact=bytes;
        }

        temp.write("game.exe",executable_save_fixture(32,32,16416));
        std::filesystem::remove(cache);
        auto file_options=initialization_options();
        file_options.analyze_executable=false;
        manually_resolve_fixture_ext(temp,file_options);
        scene::GameSession file_only(temp.root,file_options);
        require(file_only.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue with the scanner disabled");
        const auto expanded=file_only.export_pc_save();
        require(scene::pc::parse_save(expanded).message_width==1024,"disabled analysis did not use the renderer fallback");
        file_only.restore_pc_save(compact);
        require(file_only.state().dialogue.display_bytes==model.message_text &&
            file_only.pc_save_layout().loaded_message_width==256 &&
            scene::pc::parse_save(file_only.export_pc_save()).message_width==1024,
            "the original MESSAGE stride was not used for reading or overrode the write fallback");
        std::filesystem::remove(cache);
        scene::GameSession detected(temp.root,initialization_options());
        detected.restore_pc_save(expanded);
        require(detected.pc_save_layout().loaded_message_width==1024 &&
            scene::pc::parse_save(detected.export_pc_save()).message_width==256,
            "loading a wider slot overrode the executable MESSAGE width");

        temp.write("translated.exe",executable_save_fixture(32,32,65568));
        const auto conflict=scene::pc::executable_save_layout(temp.root);
        require(conflict.layer_records==32 && !conflict.message_width,"conflicting MESSAGE sizes chose a row width");
        std::filesystem::remove(cache);
        scene::GameSession conflicting(temp.root,initialization_options());
        conflicting.restore_pc_save(compact);
        require(scene::pc::parse_save(conflicting.export_pc_save()).message_width==1024,
            "an imported MESSAGE stride overrode the renderer when the executables disagreed");
        temp.write("translated.exe",executable_save_fixture(32,32,16417));
        require(!scene::pc::executable_save_layout(temp.root).message_width,"an unsupported MESSAGE length chose a row width");
    });
    suite.test("PC layout config handles both init directories and the analysis switch",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 16\n");
        std::filesystem::create_directory(temp.root/"init2");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        temp.write("game.exe",executable_save_fixture(32,32,8224,scene::pc::preview_status_bytes));
        const auto plain=temp.root/"init/emberfall-system.cfg";
        const auto preferred=temp.root/"init2/emberfall-system.cfg";
        require(!scene::GameSession::pc_save_configuration(temp.root,false) && !std::filesystem::exists(preferred),
            "inspecting the game created a layout config");
        auto disabled=initialization_options();disabled.analyze_executable=false;
        scene::GameSession files(temp.root,disabled);
        require(files.pc_save_layout().layer_records==16 && std::filesystem::is_regular_file(preferred) &&
            !std::filesystem::exists(plain),"file fallback did not write to the preferred directory");

        std::filesystem::rename(preferred,plain);
        scene::GameSession enabled(temp.root,initialization_options());
        require(enabled.pc_save_layout().layer_records==16,
            "enabling analysis unexpectedly replaced the config in init");
        const auto refreshed=scene::GameSession::pc_save_configuration(temp.root,true);
        require(refreshed && refreshed->file==plain && refreshed->executable_layout && refreshed->message_width==128 &&
            refreshed->executable_message_width && refreshed->executable_status_bytes &&
            refreshed->status_bytes==scene::pc::preview_status_bytes && !std::filesystem::exists(preferred),
            "manual regeneration did not update the existing config");

        temp.text("init2/emberfall-system.cfg","emberfall_system 1\nfile_layer_records 999\n");
        std::filesystem::remove(temp.root/"game.exe");
        scene::GameSession cached(temp.root,initialization_options());
        require(cached.step_frame(0).wait==scene::Wait::Dialogue && cached.pc_save_layout().message_width==128 &&
            scene::pc::parse_save(cached.export_pc_save()).status_bytes==scene::pc::preview_status_bytes,
            "an invalid init2 config hid the valid config in init");
        const auto inspected=scene::GameSession::pc_save_configuration(temp.root,false);
        require(inspected && inspected->file==plain && inspected->layer_records==32,
            "inspection did not report the same config used at launch");

        temp.write("game.exe",executable_save_fixture(16,16,0,scene::pc::preview_status_bytes));
        const auto mixed=scene::GameSession::pc_save_configuration(temp.root,true);
        require(mixed && mixed->executable_layout && !mixed->executable_message_width &&
            mixed->executable_status_bytes && mixed->message_width==256,
            "config inspection lost the source of a field missing from the EXE");
        std::filesystem::remove(temp.root/"game.exe");

        std::filesystem::remove(plain);
        bool invalid_rejected=false;
        try { scene::GameSession invalid(temp.root,initialization_options()); }
        catch (const std::runtime_error&) { invalid_rejected=true; }
        require(invalid_rejected,"invalid configuration was silently overwritten");
        require(scene::GameSession::pc_save_configuration(temp.root,true).has_value(),"manual regeneration failed");
        scene::GameSession regenerated(temp.root,initialization_options());
        require(regenerated.pc_save_layout().layer_records==16 && regenerated.pc_save_layout().message_width==256,
            "manually regenerated layout differs from file rules");
        const auto rewritten=read_file(preferred);
        require(std::string(rewritten.begin(),rewritten.end()).find("exe_analyzed 1")!=std::string::npos,
            "the completed fallback did not replace the invalid config");
    });
    suite.test("PC slot restores dialogue when the saved BGM is missing",[]{
        Model model;model.message=true;model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);
        temp.text("spt/bgmlist.xtx","missing,Missing track\n");
        temp.text("wgq/missing.mml","missing_intro [0: missing_loop]\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
        auto saved=scene::pc::parse_save(game.export_pc_save());
        saved.status.bgm_number=0;
        saved.status.bgm_volume=70;
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0,advance).dialogue.message_id==2,"second dialogue");
        game.restore_pc_save(scene::pc::write_save(saved));
        require(game.state().wait==scene::Wait::Dialogue && game.state().dialogue.message_id==1,
            "missing BGM prevented dialogue restore");
        const auto& warnings=game.warnings();
        require(std::any_of(warnings.begin(),warnings.end(),[](const std::string& message){
            return message.find("PC save audio: Missing WGQ segment: missing_intro")!=std::string::npos;
        }),"missing BGM was not recorded");
    });
    suite.test("A private PC load candidate reuses its initialized session and isolates rejection",[]{
        Model model;model.message=true;model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);
        const auto options=test_options();
        scene::GameSession live(temp.root,options);
        const auto first=live.step_frame(0);
        const auto slot=live.export_pc_save();
        scene::InputState advance;advance.advance=true;
        require(live.step_frame(0,advance).dialogue.sequence==2,"fixture did not leave its saved position");
        auto candidate_options=options;
        candidate_options.runtime=live.runtime()->fork();
        scene::GameSession candidate(temp.root,candidate_options);
        const auto owner=candidate.runtime();
        candidate.load_pc_save_candidate(slot);
        require(candidate.runtime()==owner && candidate.state().wait==scene::Wait::Dialogue &&
            candidate.state().dialogue.raw_bytes==first.dialogue.raw_bytes &&
            candidate.state().dialogue.message_id==first.dialogue.message_id &&
            live.state().dialogue.sequence==2,"the staged import rebuilt the runtime or changed the live session");
        bool rejected=false;
        try { live.load_pc_save_candidate(slot); }
        catch (const std::runtime_error&) { rejected=true; }
        require(rejected && live.state().dialogue.sequence==2,"in-place candidate loading accepted an active session");
    });
    suite.test("backlog starts with configured messages and respects both visibility flags",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();TempGame temp(model);
        temp.text("init/backlog.xtx","firstMessageNumber 2\nfirstMessage1 #WOpening\nfirstMessage2 continued\nbarMessage #R---\n");
        scene::GameSession game(temp.root,test_options());
        require(game.backlog().size()==2 && game.backlog()[0].text=="#WOpeningcontinued" &&
            game.backlog()[1].text=="#R---" && game.backlog()[0].configuration_text &&
            game.backlog()[0].color==0xffffff && game.backlog()[0].jump_id==0,
            "configured opening text, decoding owner or separator missing");
        temp.text("init/backlog.xtx","firstMessagePrintFlag 0\nfirstBarPrintFlag 0\n");
        scene::GameSession disabled(temp.root,test_options());
        require(disabled.backlog().empty(),"disabled initial rows were still inserted");
        temp.text("init/backlog.xtx","");
        scene::GameSession defaults(temp.root,test_options());
        require(defaults.backlog().size()==2 && !defaults.backlog()[0].text.empty() &&
            defaults.backlog()[1].text.size()==46,"PC default initial history is absent");
    });
    suite.test("PC loads without LOG preserve owned history, jumps and voice names",[]{
        Model model;model.message=true;model.code.print(1);model.code.print(2);model.code.end();TempGame temp(model);
        temp.text("init/game.xtx","saveLog 0\nJumpFlag 1\n");
        temp.text("init/backlog.xtx","firstMessagePrintFlag 0\nfirstBarPrintFlag 0\n");
        const auto options=test_options();
        auto live=std::make_unique<scene::GameSession>(temp.root,options);
        require(live->step_frame(0).wait==scene::Wait::Dialogue,"initial dialogue");
        live->capture_backlog_jump(5);const auto first=live->backlog().back().jump_id;
        const auto slot=live->export_pc_save();
        require(!scene::pc::parse_save(slot).log,"fixture unexpectedly contains LOG");
        scene::InputState advance;advance.advance=true;live->step_frame(0,advance);
        live->capture_backlog_jump(8);const auto second=live->backlog().back().jump_id;
        const auto original=live->snapshot();
        auto bad=slot;le32(bad,32,0x7fffffffU);
        bool rejected=false;try{live->restore_pc_save(bad);}catch(const std::runtime_error&){rejected=true;}
        require(rejected && live->snapshot()==original && live->backlog_jump(first).journal_cursor==5,
            "rejected no-LOG load damaged existing history or checkpoints");
        auto candidate_options=options;candidate_options.runtime=live->runtime()->fork();
        scene::GameSession candidate(temp.root,candidate_options);
        candidate.load_pc_save_candidate(slot,live.get());
        require(live->snapshot()==original && candidate.backlog().size()==2 &&
            candidate.backlog_jump(second).journal_cursor==8,"candidate did not inherit isolated complete history");
        live.reset();
        candidate.runtime()->set_system_variable(5,23);
        require(candidate.restore_backlog_jump(first,5) && candidate.state().dialogue.message_id==1 &&
            candidate.backlog().size()==1 && candidate.backlog_jump(second).journal_cursor==0 && candidate.variable(205)==23,
            "inherited jump depended on its destroyed owner or rolled back global progress");
        candidate.step_frame(0,advance);candidate.capture_backlog_jump(11);
        require(candidate.backlog().back().jump_id>second,"inherited checkpoint identity was reused");
        auto with_log=scene::pc::parse_save(slot);with_log.log.emplace();with_log.log->voice_count=1;
        scene::pc::LogEntry row;row.text="Saved history";row.color=0x123456;row.voices[0]="old_voice";
        with_log.log->entries.push_back(row);
        scene::GameSession replacement(temp.root,candidate_options);
        replacement.load_pc_save_candidate(scene::pc::write_save(with_log),&candidate);
        require(replacement.backlog().size()==1 && replacement.backlog()[0].text=="Saved history" &&
            replacement.backlog()[0].voices[0]=="old_voice" && replacement.backlog()[0].color==0x123456 &&
            replacement.backlog_jump(first).journal_cursor==0,"LOG did not replace history and revoke previous jumps");
        with_log.log->entries.clear();replacement.restore_pc_save(scene::pc::write_save(with_log));
        require(replacement.backlog().empty(),"an empty LOG retained initial or previous rows");
    });
    suite.test("clearAutoAfterLoad controls PC load auto and skip state",[]{
        for(int clear:{0,1}) {
            Model model;model.message=true;model.code.print(1);model.code.end();TempGame temp(model);
            temp.text("init/game.xtx","clearAutoAfterLoad "+std::to_string(clear)+"\n");
            scene::GameSession game(temp.root,test_options());game.step_frame(0);
            const auto slot=game.export_pc_save();
            game.runtime()->set_skip_active(true);game.set_system_parameter(nnn::NNNPARAM_AUTOMODE,1);
            game.restore_pc_save(slot);
            require(game.runtime()->skip_active()==(clear==0) &&
                game.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==(clear==0?1:0),"load ignored clearAutoAfterLoad");
        }
    });
    suite.test("backlog jump validates the cursor and truncates future dialogue",[]{
        Model model;model.message=true;model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);temp.text("init/game.xtx","JumpFlag 1\n");
        scene::GameSession game(temp.root,test_options());
        scene::InputState first;first.mouse_x=137;first.mouse_y=89;
        require(game.step_frame(0,first).wait==scene::Wait::Dialogue,"first dialogue");
        game.capture_backlog_jump(5);
        const auto jump=game.backlog().back().jump_id;
        const auto checkpoint=game.backlog_jump(jump);
        require(jump!=0 && checkpoint.journal_cursor==5 && checkpoint.mouse_x==137 && checkpoint.mouse_y==89,
                "checkpoint cursor or pointer missing");
        scene::InputState advance;advance.advance=true;
        game.step_frame(0,advance);game.capture_backlog_jump(6);
        const auto future=game.backlog().back().jump_id;
        require(future!=0 && future!=jump && !game.restore_backlog_jump(jump,6) &&
                game.state().dialogue.message_id==2,"invalid cursor changed current dialogue");
        game.runtime()->set_system_variable(5,23);
        require(game.restore_backlog_jump(jump,5) && game.state().dialogue.message_id==1 &&
                game.backlog().size()==3 && game.backlog_jump(future).journal_cursor==0 &&
                game.variable(205)==23,"rewind retained future rows or rolled back global progress");
    });
    suite.test("timed selection records a hidden CASE without recoloring the visible option",[]{
        Model model;model.message=true;
        model.selection_adjust.push_back(model.code.add({11,command,0x22220006U,1,0,0,3,0,2,50,0}));
        model.code.add({4,control,0x55560008U,1});model.code.end();
        model.code.add({4,control,0x55560008U,2});model.code.print(2);model.code.end();
        TempGame temp(model);
        scene::GameSession game(temp.root,test_options());
        const auto& choice=game.step_frame(0);
        require(choice.wait==scene::Wait::Choice && choice.selection->options.size()==1 &&
                choice.choice_remaining_ms==50,"single visible timed option");
        const auto choice_save=scene::pc::parse_save(game.export_pc_save());
        require(choice_save.status.large_comments[0]=="story" && choice_save.messages[0]=="story" &&
            game.state().choice_remaining_ms==50,"choice summary changed or treated the visible option as a name");
        require(game.step_frame(49).wait==scene::Wait::Choice,"timed option selected early");
        const auto& after=game.step_frame(1);
        require(after.wait==scene::Wait::Dialogue && after.choice_timed_out && after.dialogue.message_id==2 &&
                game.runtime()->selected_choices(3)==2,"hidden automatic CASE not selected and recorded");
        const auto visible=std::find_if(game.backlog().begin(),game.backlog().end(),[](const auto& row){return row.text=="story";});
        require(visible!=game.backlog().end() && visible->color==0xffffff,"timeout recolored the unchosen visible option");
    });
    for(const bool all:{false,true})suite.test(all?"skip-all skips both voices":"read-only skip stops before unread voice",[all]{
        Model m;m.message=true;
        for(Word serial:{1U,2U}){m.code.number(0x3333001bU,{serial});m.code.voice();m.code.print(serial);}
        m.code.end();TempGame temp(m);temp.text("spt/project.xtx","other\nsys\n");
        scene::GameSession game(temp.root,test_options());game.runtime()->mark_read(0x10001U);
        game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,all?1:0);game.set_skip_active(true);
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"first dialogue");
        require(game.state().dialogue.message_id==0x10001U&&game.skip_active(),"first identity or skip");
        auto log=game.audio().stats().log;require(log.size()==1&&log[0].action=="voice.skipped","first voice not skipped");
        scene::InputState input;input.advance=true;require(game.step_frame(0,input).wait==scene::Wait::Dialogue,"second dialogue");
        log=game.audio().stats().log;require(log.size()==2,"second voice missing");
        require((log[1].action=="voice.skipped")==all&&game.skip_active()==all,"second voice or skip gate");
        if(!all)require(!log[1].error.empty(),"missing voice did not reach audio");
    });
    for(const bool sentinel:{false,true})suite.test(sentinel?"message skip stops music after a STARTKOMA sentinel":"message skip stops music after an unread STARTKOMA",[sentinel]{
        Model m;m.code.number(0x3333001cU,{sentinel?UINT32_MAX:42U});m.code.number(nnn::audio::music,{UINT32_MAX});
        m.code.voice();m.code.present();m.code.end();TempGame temp(m);scene::GameSession game(temp.root,test_options());
        game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,0);game.set_skip_active(true);
        require(game.step_frame(0).wait==scene::Wait::Draw,"draw not reached");const auto log=game.audio().stats().log;
        require(log.size()==2&&log[0].action=="music.stop"&&log[1].action=="voice.skipped","music or voice gate");
        require(game.skip_active(),"STARTKOMA stopped skip");
    });
    suite.test("SETVAR stores its value and PC no-op functions stay silent",[]{
        Model m;m.code.number(0x33330062U,{300,7});
        for(Word code:{0x33330019U,0x3333001dU,0x3333005eU,0x3333006bU})m.code.number(code,{1});
        m.code.present();m.code.end();TempGame temp(m);scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw&&game.variable(300)==7,"SETVAR did not store the value");
        const auto& warnings=game.warnings();
        require(std::none_of(warnings.begin(),warnings.end(),[](const std::string& message){
            return message.find("Unhandled command")!=std::string::npos;
        }),"a PC no-op function was reported as unhandled");
    });
    for(const bool same:{false,true})suite.test(same?"notPlaySameMusic keeps the current track":"MUSIC restarts the same track by default",[same]{
        Model m;m.code.number(nnn::audio::music,{1});m.code.number(nnn::audio::music,{1});
        m.code.present();m.code.end();TempGame temp(m);
        temp.text("spt/bgmlist.xtx","missing,Missing track\n");
        temp.text("wgq/missing.mml","missing_intro [0: missing_loop]\n");
        if(same)temp.text("init/game.xtx","notPlaySameMusic 1\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"draw not reached");const auto log=game.audio().stats().log;
        require(log.size()==2&&!log[0].error.empty()&&(log[1].action=="music.same")==same&&log[1].error.empty()==same,
            "repeated MUSIC handling");
    });
    suite.test("a title scenario entry presets its variable before the first frame",[]{
        Model m;m.message=true;
        m.code.add({6,control,0x55560002U,0xa0000000U,1,0x80000000U|300U});
        m.code.add({4,control,0xa000007bU,13});m.code.print(2);m.code.add({3,control,0xa000007dU});
        m.code.print(1);m.code.end();TempGame temp(m);
        std::string names;for(int i=0;i<300;++i)names+="v"+std::to_string(i)+"\n";
        names+="route\n";Bytes encoded(names.begin(),names.end());for(auto& byte:encoded)byte^=0xffU;
        temp.write("spt/var.fxf",encoded);
        scene::GameSession plain(temp.root,test_options());
        require(plain.step_frame(0).dialogue.message_id==1,"an ordinary new game took the scenario branch");
        scene::GameSession entry(temp.root,test_options());
        require(entry.set_story_variable("route",1)&&!entry.set_story_variable("missing",1),"scenario variable lookup");
        require(entry.step_frame(0).dialogue.message_id==2&&entry.variable(300)==1,"the scenario value was not visible to the first script");
    });
    suite.test("MINIGAME completion applies the configured reward and requests a system save",[]{
        Model m;m.code.end();TempGame temp(m);
        Bytes vars{'r','e','w','a','r','d','\n'};for(auto& b:vars)b^=0xffU;
        temp.write("spt/var.fxf",vars);
        temp.text("init/minigame.xtx","addMiniGame 2\nminiGame1 6\nminiGame2 10\n"
            "setVarName1 reward\nsetVarType1 2\nsetVarName2 reward\nsetVarType2 3\n");
        scene::GameSession game(temp.root,test_options());
        game.take_system_save_request();
        require(!game.complete_minigame(2) && !game.take_system_save_request(),"unknown game awarded a reward");
        require(game.complete_minigame(0) && game.variable(0)==1 && game.take_system_save_request(),"count reward");
        require(game.complete_minigame(1) && game.variable(0)==3 && game.take_system_save_request(),"bit reward");
    });
    suite.test("script mouse variants are independent of the configured pointer and survive both saves",[]{
        Model m;m.message=true;m.code.print(1);
        m.code.number(0x33330055U,{2});m.code.print(2);
        m.code.number(0x33330055U,{0});m.code.print(3);m.code.end();
        TempGame temp(m);scene::GameSession game(temp.root,test_options());
        game.runtime()->set_pc_display_options(false,3);
        const auto initial=game.step_frame(0);
        require(initial.script_mouse==0 && initial.script_cursor==0,"initial pointer");
        scene::InputState advance;advance.advance=true;
        const auto& changed=game.step_frame(0,advance);
        require(changed.script_mouse==2 && changed.script_cursor==0 &&
            game.runtime()->cursor_variants()[1]==3,"MOUSENUMBER changed the configured pointer or message cursor");
        const auto snapshot=game.snapshot(),pc=game.export_pc_save();
        require(scene::pc::parse_save(pc).status.mouse_number==2,"PC save lost MOUSENUMBER");
        require(game.step_frame(0,advance).script_mouse==0,"script mouse did not reset");
        game.restore_snapshot(snapshot);
        require(game.state().script_mouse==2,"native snapshot lost MOUSENUMBER");
        game.restore_pc_save(pc);
        require(game.state().script_mouse==2 && game.runtime()->cursor_variants()[1]==3,"PC load lost a pointer variant");
    });
    suite.test("frame pacing repays a bounded number of frames",[]{
        Model m;m.code.present(30);m.code.end();TempGame temp(m);
        temp.text("init/game.xtx","frameTime 20\nmaxSkipFrame 2\nskipAdjustFrame 30\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"draw not reached");
        std::vector<unsigned> steady;
        for(int i=0;i<6;++i)steady.push_back(game.pace(20));
        require(steady==std::vector<unsigned>{20,20,20,20,20,20},"on-time updates skipped or repeated animation frames");
        require(game.pace(19)==0&&game.pace(1)==20,"pacing borrowed time from the next frame");
        game.reset_frame_pacing();
        require(game.pace(500)==20&&game.pace(20)==40&&game.pace(20)==40,"a late frame exceeded maxSkipFrame");
        Model brief;brief.code.present(1);brief.code.end();TempGame other(brief);
        scene::GameSession last(other.root,test_options());
        require(last.step_frame(0).wait==scene::Wait::Draw&&last.pace(20)==20&&last.pace(20)==20,
            "pacing ran past the remaining DRAW frames");
        auto original=system_template_fixture(1);
        le32(original,64+38*4,1);
        temp.write("sav/sysfile.org",original);
        scene::GameSession capped(temp.root,test_options());
        require(capped.runtime()->no_skip_frame()&&capped.step_frame(0).wait==scene::Wait::Draw&&
            capped.pace(500)==20&&capped.pace(20)==20&&capped.pace(20)==20,
            "PC SYSTEM DATA noSkipFrame did not cap frame repayment");
    });
    suite.test("a late frame expires a timed choice on the elapsed clock",[]{
        Model m;m.message=true;
        m.code.add({11,command,0x22220006U,1,0,0,3,0,2,250,0});
        m.code.add({4,control,0x55560008U,1});
        m.code.add({4,control,0x55560008U,2});
        m.code.print(77);m.code.end();TempGame temp(m);
        temp.text("init/game.xtx","frameTime 20\nmaxSkipFrame 2\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).choice_remaining_ms==250,"timed choice not reached");
        const auto animation=game.pace(500);
        require(animation==20,"choice animations should run one update");
        const auto& after=game.step_frame({500,animation});
        require(after.wait==scene::Wait::Dialogue && after.choice_timed_out,"animation time delayed the timeout");
    });
    suite.test("RENAMELAYER picks the configured tag and persists the bit mask",[]{
        Model m;m.code.number(0x33330062U,{0,1});m.code.number(0x33330060U,{1});
        m.code.image(0);m.code.number(effect,{0,2});m.code.present();
        m.code.image(0);m.code.number(effect,{0,2});m.code.present();m.code.end();
        TempGame temp(m);
        Bytes vars{'v','a','r','i','a','n','t','\n'};for(auto& b:vars)b^=0xffU;
        temp.write("spt/var.fxf",vars);
        temp.text("init/game.xtx","renameLayerVar variant\nrenameTagNumber 2\nrenameTag1 _green\n");
        temp.write("dwq/red.dwq",asset("tiny_red"));
        temp.write("dwq/red_green.dwq",asset("tiny_green"));
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw && game.surface().rgb[1]>0,"tagged layer was not loaded");
        const auto snapshot=game.snapshot();
        scene::GameSession restored(temp.root,test_options());restored.restore_snapshot(snapshot);
        require(restored.step_frame(20).wait==scene::Wait::Draw && restored.surface().rgb[1]>0,
            "rename mask was lost when resuming a checkpoint");
    });
    suite.test("MESSAGEEFFECT applies once and survives a native checkpoint",[]{
        Model m;m.message=true;m.code.number(0x3333006eU,{11});
        m.code.print(1);m.code.print(2);m.code.end();TempGame temp(m);
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).dialogue.effect_type==11,"first message effect");
        const auto snapshot=game.snapshot();
        game.restore_snapshot(snapshot);
        require(game.state().dialogue.effect_type==11,"restored message effect");
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0,advance).dialogue.effect_type==0,"message effect leaked to the following message");
    });
    suite.test("FILMENDENABLE skips waits and resumes commands after ENDFILM",[]{
        Model m;m.message=true;m.code.number(0x3333005dU,{1});m.code.print(1);
        m.code.number(nnn::audio::music,{UINT32_MAX});m.code.present(40);m.code.print(2);
        m.code.add({3,control,0x5556000cU});m.code.number(nnn::audio::music,{UINT32_MAX});
        m.code.print(3);m.code.end();TempGame temp(m);
        temp.text("init/game.xtx","skipFilmButtonCreateFlag 1\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).dialogue.message_id==1 && game.film_skip_available(),"film skip not enabled");
        const auto snapshot=game.snapshot();game.restore_snapshot(snapshot);
        require(game.request_film_skip() && !game.film_skip_available(),"film skip did not consume permission");
        const auto& after=game.step_frame(0);
        require(after.wait==scene::Wait::Dialogue && after.dialogue.message_id==3,"skipped past the film boundary");
        const auto log=game.audio().stats().log;
        require(log.size()==2 && log[0].action=="music.skipped" && log[1].action=="music.stop","film skip audio gate");
    });
    suite.test("background script runs one segment per frame",[]{
        Model m;m.code.end();TempGame temp(m);
        Model back;
        for(int koma=0;koma<3;++koma){back.code.present(2);back.code.add({3,control,0x5556000eU});}
        back.code.add({3,control,0x5556000cU});back.code.end();
        temp.write("spt/back.spt",script(back));
        auto preview=scene::GameSession::create_ui_preview(temp.root,test_options());
        preview->start_ui_background("back",12);
        using scene::Wait;
        std::vector<Wait> waits;
        while(waits.size()<16&&(waits.empty()||waits.back()!=Wait::Ended))
            waits.push_back(preview->step_ui_background({},false).wait);
        require(waits==std::vector<Wait>{Wait::Draw,Wait::Draw,Wait::Running,Wait::Draw,Wait::Draw,Wait::Running,
            Wait::Draw,Wait::Draw,Wait::Running,Wait::Running,Wait::Ended},"ENDKOMA or ENDFILM did not end the frame");
    });
    suite.test("a late decorative frame preserves ENDIF and DRAW boundaries",[]{
        Model m;
        m.code.add({6,control,0x55560002U,0xa0000000U,1,0x90000001U});
        m.code.add({4,control,0xa000007bU,7});
        m.code.add({3,control,0xa000007dU});
        m.code.add({3,control,0x55560013U});
        m.code.present(2);
        m.code.present(5);m.code.end();
        TempGame temp(m);temp.write("spt/back.spt",script(m));
        scene::GameSession story(temp.root,test_options());
        require(story.step_frame(0).wait==scene::Wait::Draw,"ENDIF blocked foreground execution");
        auto options=test_options();options.runtime=story.runtime();
        auto preview=scene::GameSession::create_ui_preview(temp.root,options);
        preview->start_ui_background("back",12);
        require(preview->step_ui_background({},false,4).wait==scene::Wait::Running,
            "ENDIF did not end the decorative frame");
        const auto& first=preview->step_ui_background({},false,4);
        require(first.wait==scene::Wait::Draw&&first.remaining_frames==0,"late frame ran past its first DRAW");
        story.runtime()->set_pc_display_options(true,0);
        const auto& second=preview->step_ui_background({},false,4);
        require(second.wait==scene::Wait::Draw&&second.remaining_frames==4,
            "noSkipFrame did not cap decorative pacing");
    });
    suite.test("live decorative pacing repays frame debt gradually",[]{
        Model m;m.code.present(20);m.code.end();TempGame temp(m);
        temp.text("init/game.xtx","frameTime 20\nmaxSkipFrame 5\nmaxSkipFrameBackScript 3\nskipAdjustFrame 2\n");
        temp.write("spt/back.spt",script(m));
        auto preview=scene::GameSession::create_ui_preview(temp.root,test_options());
        preview->start_ui_background("back",12);
        require(preview->step_ui_background({},false).remaining_frames==19,"first decorative frame");
        std::vector<unsigned> remaining;
        for (const auto elapsed : {300U,20U,20U,20U})
            remaining.push_back(preview->tick_ui_background({},false,elapsed).remaining_frames);
        require(remaining==std::vector<unsigned>{18,16,13,10},
            "a late update jumped ahead or lost the debt before the configured limit");
        preview->reset_frame_pacing();
        require(preview->tick_ui_background({},false,20).remaining_frames==9,"resuming kept old debt");
        preview->runtime()->set_pc_display_options(true,0);
        require(preview->tick_ui_background({},false,200).remaining_frames==8,"noSkipFrame lost its one-tick cap");
    });
    suite.test("message skip runs music commands and gallery unlocks",[]{
        Model m;m.code.number(0x3333001cU,{UINT32_MAX});m.code.number(nnn::audio::music,{1});
        m.code.number(nnn::audio::music,{UINT32_MAX});m.code.number(0x33330018U,{1,1});
        m.code.present();m.code.end();TempGame temp(m);
        temp.text("spt/bgmlist.xtx","missing,Missing track\n");
        temp.text("wgq/missing.mml","missing_intro [0: missing_loop]\n");
        temp.text("init/game.xtx","mustSetCGFlag 0\n");
        scene::GameSession game(temp.root,test_options());
        game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,1);game.set_skip_active(true);
        require(game.step_frame(0).wait==scene::Wait::Draw,"draw not reached");const auto log=game.audio().stats().log;
        require(log.size()==2&&!log[0].error.empty()&&log[1].action=="music.stop","music was dropped during message skip");
        require(game.stats().cg_unlocks==1&&game.skip_active(),"CG unlock was dropped during message skip");
    });
    suite.test("DRAW presentation follows PC message type and window overrides",[]{
        using DrawMessage=scene::DrawMessage;
        const struct Case {
            std::vector<Word> koma,message;
            bool retain;
            DrawMessage expected;
        } cases[]{
            {{2,0},{},false,DrawMessage::Window},
            {{2,0,0},{},true,DrawMessage::None},
            {{2,0,0},{2},true,DrawMessage::RetainedMessage},
            {{2,0,1},{},false,DrawMessage::Window},
            {{2,0,2},{2,1},true,DrawMessage::None},
            {{2,1,2},{},true,DrawMessage::LongBackground},
            {{2,2},{2,2},false,DrawMessage::LongBackground},
            {{2,3},{},false,DrawMessage::None},
            {{2,3},{2,2},true,DrawMessage::RetainedMessage},
        };
        for (const auto& scenario:cases) {
            Model m;m.message=true;m.message_text="Retained text";
            m.code.print(1);
            m.code.number(0x3333001cU,scenario.koma);
            if (!scenario.message.empty()) m.code.number(0x3333001bU,scenario.message);
            m.code.number(0x33330058U,{1});
            m.code.present(2);
            m.code.print(2);m.code.end();
            TempGame temp(m);
            if (scenario.retain) temp.text("init/printmessage.xtx","drawWindowWithMessageFlag 1\n");
            auto options=test_options();options.frame_ms=20;
            scene::GameSession game(temp.root,options);
            require(game.step_frame(0).wait==scene::Wait::Dialogue && game.draw_message()==DrawMessage::None,
                    "ordinary dialogue does not use the DRAW presentation");
            scene::InputState click;click.advance=true;
            const auto& waiting=game.step_frame(0,click);
            require(waiting.wait==scene::Wait::Draw && waiting.remaining_frames==2 &&
                    waiting.dialogue.display_bytes==m.message_text && game.draw_message()==scenario.expected,
                    "wrong DRAW presentation or lost preceding message");
            require(!game.request_advance(),"DRAW presentation did not inherit the click restriction");
            const auto snapshot=game.snapshot();
            require(snapshot[4]==(scenario.koma[1]==3?9:12),"DRAW message type snapshot format");
            scene::GameSession restored(temp.root,options);
            restored.restore_snapshot(snapshot);
            require(restored.state().wait==scene::Wait::Draw && restored.draw_message()==scenario.expected,
                    "restored DRAW changed its presentation");
            const auto& pending=restored.step_frame(39);
            require(pending.wait==scene::Wait::Draw && pending.remaining_frames==1,"DRAW wait ended early");
            const auto& next=restored.step_frame(1);
            require(next.wait==scene::Wait::Dialogue && next.dialogue.message_id==2 && next.dialogue.window_visible,
                    "DRAW did not finish on time or leaked its one-shot window mode");
        }
    });
    suite.test("game setup selects the original final screen layer and script limit",[]{
        for (const bool classic:{true,false}) {
            Model model;
            model.code.number(effect,{15,54,0,255,0,0});
            model.code.number(effect,{31,54,0,0,255,0});
            model.code.present(1);
            model.code.end();
            TempGame temp(model);
            temp.write(classic ? "spt/var.fxf" : "spt/var2.fxf",{0x8e,0xf5});
            if (!classic) temp.text("init/game.xtx","layerExpand 32\n");
            scene::GameSession game(temp.root,test_options());
            require(game.step_frame(0).wait==scene::Wait::Draw && game.screen_layer_active(),"wrong screen layer");
            require(game.layers()[31].enabled==!classic,"classic script enabled a layer outside its layout");
            game.capture_screen_layer(true);
            auto frame=game.take_screen_layer();
            require(static_cast<bool>(frame),"screen layer was omitted from the detached frame");
            std::array<Byte,4> message{0,0,255,255};
            frame->composite(message.data(),message.size());
            require(message==(classic ? std::array<Byte,4>{255,0,0,255} : std::array<Byte,4>{0,255,0,255}),
                "screen effect must cover the message plane");
            if (!classic) {
                temp.text("init/game.xtx","layerExpand 16\n");
                scene::GameSession capped(temp.root,test_options());
                require(capped.step_frame(0).wait==scene::Wait::Draw && capped.layers()[15].enabled &&
                    !capped.layers()[31].enabled && !capped.screen_layer_active(),
                    "expanded project with a 16-layer script limit must keep layer 15 before the message");
            }
        }
    });
    suite.test("DRAW applies the long window before the last screen layer",[]{
        Model m;
        m.code.number(effect,{0,54,0,100,100,100});
        m.code.number(0x3333001cU,{2,1,2});
        m.code.present(2);
        m.code.end();
        TempGame temp(m);
        temp.text("init/printmessage.xtx","LPrintBGMode 2\nlprintBGMultiR 33\nlprintBGMultiG -1\nlprintBGMultiB -1\n"
            "lprintBGDeltaR 5\nlprintBGDeltaG -9999\nlprintBGDeltaB -9999\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"long DRAW not reached");
        game.capture_screen_layer(true);
        auto frame=game.take_screen_layer();
        require(frame && !frame->captures_screen(),"ordinary DRAW needs a message background plane");
        std::vector<Byte> rgba(std::size_t{frame->width()}*frame->height()*4);
        frame->composite(rgba.data(),std::size_t{frame->width()}*4);
        require(rgba[0]==37 && rgba[1]==37 && rgba[2]==37,"wrong original fixed-point long-window colors");
        std::fill(rgba.begin(),rgba.end(),0);
        frame->composite(rgba.data(),std::size_t{frame->width()}*4,false);
        require(rgba[0]==100 && rgba[1]==100 && rgba[2]==100,"hidden window must leave the scene alone");
        require(game.surface().rgb[0]==100,"window decoration changed the native scene cache");
    });
    suite.test("Long message image precedes the filter and follows its own hide setting",[]{
        for (const auto first_command:{0x22220002U,0x22220003U}) for (const bool hide_image:{false,true}) {
            Model model;model.message=true;
            model.code.number(effect,{0,54,0,100,100,100});
            model.code.add({6,command,first_command,0,1,0});
            model.code.end();
            TempGame temp(model);
            temp.write("sys/insert.dwq",asset("tiny_red"));
            temp.text("init/printmessage.xtx","LPrintAddImageFlag 1\nFilenameLPrintImage insert\nLPrintBGMode 2\n"
                "lprintBGMultiR 50\nlprintBGMultiG 50\nlprintBGMultiB 50\naddLPrintImageOffWithWindow "+
                std::to_string(hide_image?1:0)+"\n");
            scene::GameSession game(temp.root,test_options());
            require(game.step_frame(0).wait==scene::Wait::Dialogue && game.state().dialogue.layout_command==0x22220002U,
                "LPRINT or initial APPEND did not establish long-message layout");
            game.set_message_plane(nullptr);
            require(game.surface().rgb==Bytes({127,0,0}),"LPrintBG did not filter the additional image");
            auto hidden=std::make_shared<emberfall::render::MessagePlane>();hidden->show_backdrop=false;
            game.set_message_plane(hidden);
            require(game.surface().rgb==(hide_image?Bytes({100,100,100}):Bytes({255,0,0})),
                "additional image did not honor addLPrintImageOffWithWindow independently of the backdrop");
        }
    });
    suite.test("PREPAREOVERRAP keeps the last DRAW if host capture fails",[]{
        Model model;
        model.code.number(effect,{0,54,0,64,0,0});
        model.code.present();
        model.code.number(effect,{0,54,0,0,64,0});
        model.code.number(0x33330011U,{}); // PREPAREOVERRAP
        model.code.number(0x22220005U,{0,2}); // OVERRAP
        model.code.end();
        TempGame temp(model);
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"initial DRAW not reached");
        const auto displayed=game.surface().rgb;
        require(displayed==Bytes{64,0,0},"initial DRAW pixels");

        unsigned attempts=0;
        const auto capture=[&](emberfall::render::Surface& frame) {
            require(frame.rgb==displayed,"host must receive the last DRAW as its base");
            ++attempts;
            return false;
        };
        const auto period=game.frame_ms();
        require(game.step_frame({period,period},{},capture).wait==scene::Wait::Overlap && attempts==1,
            "overlap must use the single capture from PREPAREOVERRAP");
        require(game.surface().rgb==displayed,"overlap frame zero must match the last DRAW");
        require(game.step_frame(period).wait==scene::Wait::Overlap && game.surface().rgb==Bytes{32,32,0},
            "overlap midpoint must blend the displayed DRAW and the new layers");
        require(game.step_frame(period).wait==scene::Wait::Running && game.surface().rgb==Bytes{0,64,0},
            "overlap must end on the new layers");
    });
    suite.test("successive overlaps try host capture after a decorated endpoint",[]{
        for (const bool captured:{true,false}) {
            Model model;model.message=true;
            model.code.number(effect,{0,54,0,100,100,100});
            model.code.number(0x3333001cU,{2,1,2}); // STARTKOMA with a long window
            model.code.number(0x22220005U,{0,2});
            model.code.print(1);
            model.code.number(effect,{0,54,0,0,80,0});
            model.code.number(0x33330011U,{});
            model.code.number(0x22220005U,{0,2});
            model.code.end();
            TempGame temp(model);
            temp.text("init/printmessage.xtx","LPrintBGMode 2\nlprintBGMultiR 50\n");
            scene::GameSession game(temp.root,test_options());
            require(game.step_frame(0).wait==scene::Wait::Overlap,"first overlap not reached");
            const auto period=game.frame_ms();
            require(game.step_frame(2*period).wait==scene::Wait::Running,"first overlap endpoint not reached");
            const auto endpoint=game.surface().rgb;
            require(endpoint==Bytes{50,50,50},"first endpoint must contain the long window");
            require(game.step_frame(0).wait==scene::Wait::Dialogue,"intervening PRINT not reached");
            // Only the host message plane changed. No new native surface was requested.
            unsigned attempts=0;
            const auto capture=[&](emberfall::render::Surface& source){
                ++attempts;
                require(source.rgb==Bytes{100,100,100},"the new message must be drawn on the undecorated scene");
                if (captured) source.rgb={12,24,200};
                return captured;
            };
            scene::InputState click;click.advance=true;
            require(game.step_frame({0,0},click,capture).wait==scene::Wait::Overlap,"second overlap not reached");
            require(attempts==1,"the decorated endpoint bypassed host capture");
            require(game.surface().rgb==(captured ? Bytes{12,24,200} : endpoint),
                "frame zero did not use the current capture or its displayed fallback");
        }
    });
    for (const Word transition:{draw,0x22220005U}) suite.test(transition==draw?"DRAW then APPEND":"OVERRAP then APPEND",[transition]{
        Model m;m.message=true;m.message_text="Old";
        m.code.add({6,command,0x22220002U,0,1,0});
        if (transition==draw) m.code.present(2);
        else m.code.number(transition,{0,2});
        m.code.add({6,command,0x22220003U,0,2,0});
        m.code.end();
        TempGame temp(m);
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).dialogue.layout_command==0x22220002U,"initial LPRINT mode");
        scene::InputState click;click.advance=true;
        const auto wait=transition==draw?scene::Wait::Draw:scene::Wait::Overlap;
        require(game.step_frame(0,click).wait==wait,"did not reach transition");
        const auto snap=game.snapshot();
        scene::GameSession restored(temp.root,test_options());
        restored.restore_snapshot(snap);
        if (transition!=draw) require(restored.step_frame(0,click).wait==scene::Wait::Running,"overlap endpoint");
        const auto& next=restored.step_frame(0,click);
        require(next.wait==scene::Wait::Dialogue && next.dialogue.layout_command==0x22220001U &&
                next.dialogue.window_visible && next.dialogue.display_bytes=="OldOld","APPEND must use the compact window after a transition");
        require(restored.append_prefix()=="Old","old text prefix must be available for the new layout");
        restored.set_text_length(6,3);
        require(restored.visible_text()==3 && restored.append_prefix().empty(),"initial visible text must use the projected prefix once");
    });
    suite.test("LPRINT and its APPEND keep option permission separate from the compact window",[]{
        Model m;m.message=true;
        m.code.add({6,command,0x22220002U,0,1,0});
        m.code.add({6,command,0x22220003U,0,2,0});
        m.code.number(0x3333005aU,{1});
        m.code.add({6,command,0x22220002U,0,3,0});
        m.code.end();TempGame temp(m);scene::GameSession game(temp.root,test_options());
        const auto& first=game.step_frame(0);
        require(first.wait==scene::Wait::Dialogue && first.dialogue.layout_command==0x22220002U &&
                !first.dialogue.window_visible && game.options_enabled(),"LPRINT wrongly tied options to the compact window");
        scene::InputState click;click.advance=true;
        const auto& appended=game.step_frame(0,click);
        require(appended.wait==scene::Wait::Dialogue && appended.dialogue.layout_command==0x22220002U &&
                !appended.dialogue.window_visible && game.options_enabled(),"APPEND did not keep LPRINT presentation");
        require(game.step_frame(0,click).wait==scene::Wait::Dialogue && !game.options_enabled(),"LPRINT ignored OPTIONOFF");
    });
    suite.test("themed configuration samples share the system sound buffer cursor",[]{
        Model model;model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","useSystemVoice 1\n");
        temp.text("init/config.xtx","extSeFlag 1\nuseConfigSeVoice 1\nvoiceSameBufferFlag 1\n"
            "soundSeNumber 1\nvoiceSeNumber 2\nvoiceSeBunkatsu 0\nvoiceIsVoice 1\n");
        temp.text("nya/systemse.xtx","neutral,SE\n");
        temp.text("nya/systemvoice1.xtx","click,SE\n");
        temp.text("nya/configse.xtx","neutral,SE\nneutral,Voice\n");
        temp.text("nya/configsevoice1.xtx","themed_se,SE\nthemed_voice,Voice\n");
        for (const auto* name:{"click","themed_se","themed_voice"})
            temp.write(std::string("vaw/sys/")+name+".vaw",pcm_vaw(1,44100,16,{0,16,0,32}));
        nnn::audio::Settings options;options.record_events=true;
        nnn::audio::GameAudio audio(temp.root,options);
        audio.set_system_voice_selection(1);
        require(audio.play_config_feedback(2,40,100).empty() && audio.play_system_se(0).empty() &&
            audio.play_config_feedback(3,40,100).empty(),"configured samples can be decoded");
        const auto events=audio.stats().log;
        require(events.size()==3 && events[0].channel==1 && events[0].clips.at(0).name=="themed_se" &&
            events[1].channel==0 && events[1].clips.at(0).name=="click" &&
            events[2].channel==0 && events[2].clips.at(0).name=="themed_voice",
            "a same-buffer configuration voice must replace the most recent ordinary system sound");
    });
    for(const unsigned bits:{8U,16U})suite.test("PCM VAW playback "+std::to_string(bits),[bits]{
        Model m;m.code.end();TempGame temp(m);temp.text("spt/selist.xtx","sample\n");
        const Bytes samples=bits==8?Bytes{0,255,64,192,128}:Bytes{0,64,0,192,255,127,0,128,1};
        temp.write("vaw/se/sample.vaw",pcm_vaw(bits==8?1U:2U,44100,bits,samples));
        nnn::audio::Settings settings;settings.record_events=true;nnn::audio::GameAudio audio(temp.root,settings);
        nnn::SystemEvent event;event.opcode=nnn::audio::sound;event.parameters={0,0};
        require(audio.submit(event).empty(),"PCM submit failed");const auto stats=audio.stats();
        require(stats.errors==0&&stats.log.size()==1&&stats.log[0].clips.size()==1,"PCM log");
        const auto& clip=stats.log[0].clips[0];require(clip.rate==44100&&clip.channels==(bits==8?1U:2U)&&clip.frames==(bits==8?5U:2U),"PCM format/partial frame");
        std::int16_t output[8]{};audio.pull(output,4);require(std::any_of(std::begin(output),std::end(output),[](auto s){return s!=0;}),"silent PCM output");
    });
    suite.test("24-bit PCM VAW preserves sign and stereo channel order",[]{
        Model m;m.code.end();TempGame temp(m);temp.text("spt/selist.xtx","sample\n");
        const Bytes samples{0xff,0xff,0x7f,0x00,0x00,0x80,0xab,0x34,0x12,0x11,0xcc,0xed};
        temp.write("vaw/se/sample.vaw",pcm_vaw(2,44100,24,samples));
        nnn::audio::Settings settings;settings.sound_volume=100;settings.record_events=true;
        nnn::audio::GameAudio audio(temp.root,settings);
        nnn::SystemEvent event;event.opcode=nnn::audio::sound;event.parameters={0,0};
        require(audio.submit(event).empty(),"24-bit PCM submit failed");
        std::array<std::int16_t,4> output{};audio.pull(output.data(),2);
        require(output==std::array<std::int16_t,4>{32767,-32768,0x1234,-0x1234},"24-bit PCM conversion or interleave differs");
        const auto stats=audio.stats();
        const auto& clip=stats.log.at(0).clips.at(0);
        require(clip.rate==44100&&clip.channels==2&&clip.frames==2&&stats.sound_frames==2,"24-bit PCM frame geometry differs");
    });
    for(int variant=0;variant<4;++variant)suite.test("PCM VAW rejects invalid variant "+std::to_string(variant),[variant]{
        Model m;m.code.end();TempGame temp(m);temp.text("spt/selist.xtx","sample\n");
        auto bytes=pcm_vaw(2,44100,16,{1,2,3,4});
        if(variant==0)bytes[57]='1';else if(variant==1)bytes[84]=3;else if(variant==2)bytes[96]=2;else le32(bytes,104,100);
        temp.write("vaw/se/sample.vaw",bytes);nnn::audio::Settings settings;settings.record_events=true;
        nnn::audio::GameAudio audio(temp.root,settings);nnn::SystemEvent event;event.opcode=nnn::audio::sound;event.parameters={0,0};
        const auto error=audio.submit(event);require(!error.empty()&&audio.stats().errors==1,"invalid PCM accepted");
        if(variant==0)require(error.find("Unsupported VAW PACKTYPE=1")!=std::string::npos,"pack type error");
        if(variant==3)require(error.find("Truncated VAW PCM data")!=std::string::npos,"truncated PCM error");
    });
    suite.test("DWQ routes select a pack and numeric patch level before caching",[]{
        Model m;m.code.end();TempGame temp(m);
        temp.text("init/game.xtx","dwqPackLevel 11\n");
        const auto pack=[&](const std::string& stem,const std::string& name,const char* picture) {
            Bytes gtb(12U,0);le32(gtb,0,1);
            gtb.insert(gtb.end(),name.begin(),name.end());gtb.push_back(0);
            temp.write(stem+".gtb",gtb);temp.write(stem+".gpk",asset(picture));
        };
        pack("dwq/sys0","ta_slot","tiny_red");
        pack("sys0","root_pack_slot","tiny_green");
        pack("dwq/ta2","ta_slot","tiny_red");
        pack("ta2","ta_slot","tiny_alpha");
        pack("ta10","ta_slot","tiny_green");
        pack("dwq/ta11","ta_slot","tiny_red");
        const std::string trail_backslash="\x81\x5c";
        pack("dwq/sc0",trail_backslash,"tiny_alpha");
        temp.write("dwq/ev/ta_slot.dwq",asset("tiny_red"));
        temp.write("sys/root_loose_slot.dwq",asset("tiny_green"));
        scene::GameAssets assets(temp.root,1024);
        const auto sys=assets.image("sys/ta_slot"),ta=assets.image("ta\\ta_slot");
        require(sys->source=="sys0.gpk" && ta->source=="ta10.gpk" && sys->pixels.rgba!=ta->pixels.rgba,
            "same basename aliased different packs or selected the wrong level");
        require(assets.image("SYS\\TA_SLOT.DWQ")==sys && assets.image(ta->asset_id)==ta,
            "physical resource did not reuse its cached texture");
        require(assets.image("sys/sc/"+trail_backslash)->source=="sc0.gpk", "CP932 trail split the member name");
        require(assets.image("ev/ta_slot")->asset_id=="@loose/dwq/ev/ta_slot", "missing exact loose fallback");
        const auto root_pack=assets.image("sys/root_pack_slot"),root_loose=assets.image("sys/root_loose_slot");
        require(root_pack->asset_id=="@root-pack/sys0/root_pack_slot" && assets.image(root_pack->asset_id)==root_pack &&
            root_loose->asset_id=="@loose/sys/root_loose_slot" && assets.pc_reference(*root_pack).empty() &&
            assets.pc_reference(*root_loose).empty(),"root assets were missing or reported as PC-compatible");
        bool missing=false;
        try {assets.image("bg/ta_slot");} catch (const std::runtime_error&) {missing=true;}
        require(missing,"explicit path fell back to an unrelated pack");
        const auto low=assets.image("@pack/ta2/ta_slot");
        require(low!=sys && low!=ta && assets.pc_reference(*ta).empty() &&
            assets.image(assets.pc_reference(*low),true)==low &&
            assets.image(assets.pc_reference(*sys),true)==sys,"physical or PC save identity changed");
        temp.text("init/game.xtx","dwqPackLevel 3\n");
        scene::GameAssets same_level(temp.root,1024);
        require(same_level.image("ta/ta_slot")->asset_id==low->asset_id,"dwq position lost a same-level tie");
        emberfall::render::Layers live(1,1),restored(1,1);
        live.bind(0,sys,false);live.bind(1,low,false);live.bind(2,ta,false);
        nnn::snapshot::Writer out;live.save_snapshot(out);
        nnn::snapshot::Reader in(out.bytes);
        restored.load_snapshot(in,[&](const std::string& name){return assets.image(name);});
        require(!in.remaining() && restored.slots()[0].texture==sys && restored.slots()[1].texture==low &&
            restored.slots()[2].texture==ta,
            "layer snapshot lost its physical resource identity");
    });
    suite.test("snapshot validates before replacing live scene and reuses its caches",[]{
        Model m;
        m.code.image(4,1);m.code.number(effect,{4,0});m.code.present();
        m.code.image(4,2);m.code.number(effect,{4,0});m.code.present();m.code.end();
        TempGame temp(m);
        temp.write("dwq/red.dwq",asset("tiny_red"));
        temp.write("dwq/green.dwq",asset("tiny_green"));
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"first frame missing");
        const auto first=game.surface().rgb;
        const auto saved=game.snapshot();
        const auto owner=game.runtime();const auto* audio=&game.audio();
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(20,advance).wait==scene::Wait::Draw,"second frame missing");
        const auto second=game.surface().rgb;
        const auto decodes=game.stats().decodes;
        require(first!=second,"fixture must change pixels");

        auto corrupt=saved;corrupt.push_back(0);
        bool rejected=false;
        try {game.restore_snapshot(corrupt);}
        catch (const std::exception&) {rejected=true;}
        require(rejected&&game.surface().rgb==second,"late validation modified the live frame");

        game.restore_snapshot(saved);
        require(game.surface().rgb==first&&game.stats().decodes==decodes,"compact snapshot missed cached layer");
        require(game.runtime()==owner && &game.audio()==audio,"restore replaced a live owner");
    });
    suite.test("BGM repeat counts retain PC metadata and distinguish whole-program from MML loops",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();TempGame temp(model);
        temp.text("spt/bgmlist.xtx","first,First\nloop,Loop\n");
        temp.write("wgq/first.wgq",read_file(fixtures/"assets/tone_first.wgq"));
        temp.text("wgq/loop.mml","[0: first]\n");
        nnn::audio::Settings settings;settings.record_events=true;
        std::uint64_t duration=0;
        for (const int count:{INT32_MIN,-3,-1,0,1,2}) {
            nnn::audio::GameAudio audio(temp.root,settings);
            nnn::SystemEvent cue;cue.opcode=nnn::audio::music;cue.parameters={1,count,0,0,0};
            require(audio.submit(cue).empty() && audio.state().bgm.active,"BGM count fixture did not start");
            const auto clip=audio.stats().log.back().clips.at(0);
            duration=(clip.frames*audio.sample_rate()+clip.rate-1)/clip.rate;
            require(duration>1 && audio.pc_state().music_plays==count,"BGM normalized its saved PC loop count");
            audio.skip_frames(duration-1);require(audio.state().bgm.active,"BGM stopped before its first program ended");
            audio.skip_frames(1);
            require(audio.state().bgm.active==(count==0 || count>1),"BGM whole-program repeat condition differs from PC");
            audio.skip_frames(duration);
            require(audio.state().bgm.active==(count==0),"Finite BGM repeat count did not end after its final pass");
            require(audio.pc_state().music_plays==count,"Natural BGM EOF erased the original repeat request");
        }
        nnn::audio::GameAudio loop(temp.root,settings);
        nnn::SystemEvent cue;cue.opcode=nnn::audio::music;cue.parameters={2,-1,0,0,0};
        require(loop.submit(cue).empty(),"MML loop fixture did not start");
        loop.skip_frames(duration*3);
        require(loop.state().bgm.active && loop.state().bgm.looping && loop.pc_state().music_plays==-1,
            "Negative whole-program repeat count disabled MML's internal loop");
        cue.parameters={1,-1,0,0,0};require(loop.submit(cue).empty(),"One-pass restart fixture did not start");
        loop.skip_frames(1);nnn::snapshot::Writer saved;loop.save_snapshot(saved);
        nnn::snapshot::Reader reader(saved.bytes);loop.load_snapshot(reader,false,{},false,true);
        require(reader.remaining()==0 && loop.state().bgm.source_frame==0 && !loop.state().bgm.looping &&
            loop.pc_state().music_plays==-1,"Quick-load BGM restart changed the saved negative repeat contract");
        loop.skip_frames(duration);require(!loop.state().bgm.active,"Quick-load restart treated negative count as infinite");
        loop.play_music_preview("first",-1,80);loop.skip_frames(duration);
        require(!loop.state().bgm.active,"Music preview treated negative count as infinite");
        scene::GameSession game(temp.root,test_options());game.step_frame(0);
        require(game.audio().submit(cue).empty(),"Story BGM fixture did not start");
        const auto pc=game.export_pc_save();game.restore_pc_save(pc);
        require(game.audio().pc_state().music_plays==-1 && !game.audio().state().bgm.looping,
            "Dialogue PC load rejected or changed a legal negative BGM repeat count");
    });
    suite.test("menu music inheritance retains both crossfade tracks without script audio",[]{
        Model model;model.code.end();TempGame temp(model);
        temp.text("spt/bgmlist.xtx","first,First\nsecond,Second\n");
        temp.write("wgq/first.wgq",read_file(fixtures/"assets/tone_first.wgq"));
        temp.write("wgq/second.wgq",read_file(fixtures/"assets/tone_second.wgq"));
        temp.text("spt/selist.xtx","sample\n");
        temp.write("vaw/se/sample.vaw",pcm_vaw(1,44100,8,{148,158,168,178}));
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        nnn::audio::GameAudio source(temp.root),target(temp.root);
        nnn::SystemEvent music;music.opcode=nnn::audio::music;music.parameters={1,0,0,0,0};
        require(source.submit(music).empty(),"first inherited BGM fixture failed");
        std::array<std::int16_t,512> warm{};source.pull(warm.data(),warm.size()/2);
        music.parameters={2,0,0,3,2};require(source.submit(music).empty(),"crossfading inherited BGM fixture failed");
        source.pull(warm.data(),warm.size()/2);
        nnn::SystemEvent speech;speech.opcode=nnn::audio::voice;speech.text="line";speech.parameters={0,2,0,1};
        nnn::SystemEvent sound;sound.opcode=nnn::audio::sound;sound.parameters={0,0,0,1};
        require(source.submit(speech).empty() && source.submit(sound).empty(),"script audio fixture failed");
        target.inherit_music(source);
        const auto state=target.state();
        require(state.bgm.active && state.bgm.fading && state.bgm.source_frame==source.state().bgm.source_frame &&
            std::none_of(state.voices.begin(),state.voices.end(),[](const auto& track){return track.active;}) &&
            std::none_of(state.sounds.begin(),state.sounds.end(),[](const auto& track){return track.active;}),
            "menu inheritance reset its BGM cursor/fade or copied script voice/SE");
        source.stop_script_audio();
        std::array<std::int16_t,4096> expected{},actual{};
        source.pull(expected.data(),expected.size()/2);target.pull(actual.data(),actual.size()/2);
        require(expected==actual && std::any_of(actual.begin(),actual.end(),[](auto sample){return sample!=0;}),
            "inherited incoming and outgoing tracks diverged during the same PCM interval");
        auto settings=nnn::audio::Settings{};settings.sample_rate=source.sample_rate()==44100?48000:44100;
        nnn::audio::GameAudio different_rate(temp.root,settings);
        music.parameters={1,0,0,0,0};require(different_rate.submit(music).empty(),"different-rate fixture failed");
        different_rate.pull(warm.data(),warm.size()/2);
        nnn::snapshot::Writer before,after;different_rate.save_snapshot(before);
        bool refused=false;try {different_rate.inherit_music(source);} catch(const std::invalid_argument&) {refused=true;}
        different_rate.save_snapshot(after);
        require(refused && before.bytes==after.bytes,"sample-rate rejection changed the destination music state");
    });
    suite.test("finished current-line voices remain replayable through PC and native saves",[]{
        Model model;model.message=true;model.code.voice();model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);temp.text("init/game.xtx","saveLog 0\nplayLoadVoiceFlag 1\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.audio().pc_state().voice_exist_count[0]==1,
            "VOICE/PRINT did not establish the PC current-message counter");
        std::array<std::int16_t,32> pcm{};game.audio().pull(pcm.data(),pcm.size()/2);
        require(!game.audio().state().voices[0].active,"short fixture voice did not finish");
        nnn::SystemEvent control;control.opcode=nnn::audio::set_voice_flag;control.parameters={3};
        game.audio().submit(control); // Reclaim the finished PCM, retaining only replay metadata.
        const auto native=game.snapshot();
        nnn::snapshot::Reader inspected(native);scene::GameSession::inspect_snapshot(inspected);
        const auto slot=game.export_pc_save();
        const auto saved=scene::pc::parse_save(slot);
        require(saved.status.voice_exist_count[0]==1 && saved.status.loop_voice_names[0]=="aa_voice" &&
            saved.status.loop_voice[0][0]==0,"a naturally finished voice disappeared from GAMESTATUS");
        scene::GameSession restored(temp.root,test_options());restored.restore_snapshot(native);
        require(!restored.audio().state().voices[0].active && restored.audio().pc_state().voice_names[0]=="aa_voice" &&
            restored.audio().pc_state().voice_exist_count[0]==1,"native snapshot resumed PCM or lost finished-voice metadata");
        restored.restore_pc_save(slot);
        require(restored.audio().state().voices[0].active && restored.audio().state().voices[0].source_frame==0,
            "playLoadVoiceFlag did not replay the saved current line");
        scene::InputState advance;advance.advance=true;restored.step_frame(0,advance);
        require(restored.audio().pc_state().voice_exist_count[0]==0,"the following PRINT retained an expired current-line voice");
        const auto later=restored.export_pc_save();restored.restore_pc_save(later);
        require(!restored.audio().state().voices[0].active,"a later unvoiced line replayed an expired one-shot");
    });
    suite.test("voice stop and message boundaries preserve distinct PC replay and loop state",[]{
        Model model;model.code.end();TempGame temp(model);
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        nnn::audio::GameAudio audio(temp.root);
        nnn::SystemEvent event;event.opcode=nnn::audio::voice;event.text="line";event.parameters={0,2,0,1};
        require(audio.submit(event).empty(),"loop voice fixture failed");audio.message_started();
        event.parameters={-1,2};require(audio.submit(event).empty(),"stop voice failed");
        const auto stopped=audio.pc_state();
        require(stopped.voice_names[2]=="line" && stopped.voice_exist_count[2]==1 && stopped.voices[2][0]==0,
            "ordinary VOICE stop erased replay metadata or left a loop armed");
        audio.message_started();require(audio.pc_state().voice_exist_count[2]==0,"message counter did not expire");
        audio.stop_script_audio();require(!audio.has_pc_voice_state(),"stop-all retained prior script voice metadata");
    });
    suite.test("a failed VOICE replaces the saved request and cannot revive its old loop",[]{
        Model model;model.message=true;
        model.strings.push_back("aa_missing");
        model.strings.push_back("");
        model.code.number(nnn::audio::voice,{4,2,0,1});model.code.print(1);
        model.code.number(nnn::audio::voice,{5,2,bits(-3),1});model.code.print(2);
        model.code.number(nnn::audio::voice,{4,2,0,1});model.code.print(3);
        model.code.number(nnn::audio::voice,{6,2,0,1});model.code.print(4);model.code.end();
        TempGame temp(model);temp.text("init/game.xtx","saveLog 0\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        scene::GameSession game(temp.root,test_options());
        scene::InputState advance;advance.advance=true;
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.audio().state().voices[2].looping,"old voice was not playing");
        const auto verify=[&](const std::string& name,int id) {
            require(!game.audio().state().voices[2].active,"failed VOICE kept the previous loop playing");
            const auto slot=game.export_pc_save();
            const auto status=scene::pc::parse_save(slot).status;
            require(status.loop_voice_names[2]==name && status.loop_voice[2][0]==1 &&
                status.loop_voice[2][1]==id && status.loop_voice[2][2]==(name.empty()?0:-3) &&
                status.voice_exist_count[2]==1,"PC save retained the previous VOICE request");
            scene::GameSession candidate(temp.root,test_options());
            candidate.load_pc_save_candidate(slot);
            require(!candidate.audio().state().voices[2].active && candidate.audio().pc_state().voice_names[2]==name,
                "PC load played another voice or dropped the failed request");
            candidate.restore_snapshot(game.snapshot());
            const auto restored=candidate.audio().pc_state();
            require(!candidate.audio().state().voices[2].active && restored.voice_names[2]==name &&
                restored.voices[2][0]==1 && restored.voices[2][1]==id && restored.voice_exist_count[2]==1,
                "native load lost the failed request");
            game.audio().suspend_script_audio();game.audio().restart_loop_script_audio();
            require(!game.audio().state().voices[2].active,"menu return restarted the replaced loop");
        };
        require(game.step_frame(0,advance).wait==scene::Wait::Dialogue,"missing voice stopped the script");
        verify("aa_missing",5);
        require(game.step_frame(0,advance).wait==scene::Wait::Dialogue && game.audio().state().voices[2].looping,
            "valid voice failed after the missing request");
        require(game.step_frame(0,advance).wait==scene::Wait::Dialogue,"empty voice stopped the script");
        verify("",6);
    });
    suite.test("a missing waiting VOICE owns its work until the corresponding line ends",[]{
        Model model;model.code.end();TempGame temp(model);
        temp.text("init/game.xtx","checkSameCharaMustChannel1 1\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        temp.text("cdvaw/aa/aa_broken.vaw","invalid voice data");
        temp.write("cdvaw/bb/bb_effect.vaw",pcm_vaw(1,44100,8,{138,148,158,168}));
        const auto cue=[](const char* name,int channel,bool loop) {
            nnn::SystemEvent event;event.opcode=nnn::audio::voice;event.text=name;
            event.parameters={0,channel,0,loop?1:0};return event;
        };
        using nnn::audio::GameAudio;
        GameAudio game(temp.root);
        require(game.submit(cue("aa_voice",0,true)).empty(),"could not start a replaceable loop");
        require(!game.submit(cue("aa_broken",0,false)).empty() && !game.state().voices[0].active,
            "undecodable replacement did not stop the old loop");
        require(game.pc_state().voice_names[0]=="aa_broken" && game.pc_state().voices[0][0]==0 && game.stats().errors==1,
            "decode failure retained the old loop work");
        require(game.submit(cue("aa_voice",0,false)).empty() && game.submit(cue("bb_effect",3,true)).empty(),
            "could not start the line and unrelated effect");
        require(!game.submit(cue("aa_missing",3,true)).empty() && game.state().voices[3].name=="bb_effect" &&
            game.pc_state().voice_names[3]=="aa_missing","waiting request lost its name or interrupted the unrelated effect");
        nnn::snapshot::Writer saved;game.save_snapshot(saved);
        GameAudio restored(temp.root);
        nnn::snapshot::Reader reader(saved.bytes);restored.load_snapshot(reader);
        require(restored.state().voices[3].name=="bb_effect" && restored.pc_state().voice_names[3]=="aa_missing",
            "native load crossed the active and waiting voice owners");
        std::array<std::int16_t,32> pcm{};
        restored.pull(pcm.data(),pcm.size()/2);restored.advance_script_voices();
        require(!restored.state().voices[3].active && restored.pc_state().voices[3][0]==1,
            "releasing unavailable voice work revived an older effect or erased the saved loop request");
        game.suspend_script_audio();game.restart_loop_script_audio();
        require(!game.state().voices[3].active,"menu restart attached the new loop work to the old effect");
    });
    suite.test("native audio preserves other empty VOICE work after the message count expires",[]{
        Model model;model.code.end();TempGame temp(model);
        nnn::audio::GameAudio audio(temp.root);
        nnn::SystemEvent cue;cue.opcode=nnn::audio::voice;cue.text="";cue.parameters={0,2,-3,0,12};
        require(!audio.submit(cue).empty(),"empty resource did not warn");
        audio.message_started();audio.message_started();
        const auto saved=audio.pc_state();
        require(audio.has_pc_voice_state() && saved.voice_exist_count[2]==0 && saved.voices[2][0]==0 && saved.voices[2][1]==0 &&
            saved.voices[2][2]==-3 && saved.voices[2][3]==12,"voice work was lost after two unvoiced messages");
        nnn::snapshot::Writer encoded;audio.save_snapshot(encoded);
        nnn::audio::GameAudio restored(temp.root);
        nnn::snapshot::Reader reader(encoded.bytes);restored.load_snapshot(reader);
        require(reader.remaining()==0 && restored.pc_state().voices[2]==saved.voices[2],"native snapshot lost silent voice parameters");
    });
    suite.test("completed voice fades disarm saved loops before and after PCM retirement",[]{
        Model model;model.code.end();TempGame temp(model);
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        nnn::audio::GameAudio audio(temp.root);
        nnn::SystemEvent event;event.opcode=nnn::audio::voice;event.text="line";event.parameters={0,2,0,1};
        require(audio.submit(event).empty(),"loop voice fixture failed");
        event.opcode=nnn::audio::next_fade_voice;event.parameters={1};require(audio.submit(event).empty(),"fade setup failed");
        event.opcode=nnn::audio::volume_voice;event.parameters={2,-100};require(audio.submit(event).empty(),"fade volume failed");
        require(audio.pc_state().voices[2][0]==1,"a pending fade stopped its loop early");
        std::array<std::int16_t,9600> pcm{};audio.pull(pcm.data(),pcm.size()/2);
        require(!audio.state().voices[2].active && audio.pc_state().voices[2][0]==0,"completed fade retained saved loop flag");
        event.opcode=nnn::audio::set_voice_flag;event.parameters={3};audio.submit(event);
        require(audio.pc_state().voices[2][0]==0 && audio.pc_state().voice_names[2]=="line",
            "PCM retirement lost the completed stop or current-message voice name");
    });
    suite.test("configured same-character script voices queue effects and preserve other roles",[]{
        using nnn::audio::GameAudio;
        Model model;model.message=true;
        model.strings.push_back("AA_effect");
        model.code.voice();model.code.add({6,system_function,nnn::audio::voice,2,5,2});
        model.code.print(1);model.code.print(2);model.code.end();
        TempGame temp(model);
        temp.text("spt/charaname.xtx","0,header\naa,First\nbb,Second\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{138,148,158,168}));
        temp.write("cdvaw/aa/aa_effect.vaw",pcm_vaw(1,44100,8,{168,178,188,198}));
        temp.write("cdvaw/bb/bb_effect.vaw",pcm_vaw(1,44100,8,{178,188,198,208}));
        const auto voice=[](GameAudio& audio,int channel,const char* name,bool loop=false,bool no_wait=false,
                            nnn::audio::AudioGate gate={},int number=1,int gain=0) {
            nnn::SystemEvent cue;cue.opcode=nnn::audio::voice;if(name)cue.text=name;
            cue.parameters={name?number:-1,channel,gain,loop?1:0,0,0,0,0,0,0,0,0,no_wait?1:0};
            require(audio.submit(cue,"spt/sys.spt",0,gate).empty(),"Script voice fixture failed");
        };
        const auto control=[](GameAudio& audio,Word op,std::vector<nnn::Value> values) {
            nnn::SystemEvent cue;cue.opcode=op;cue.parameters=std::move(values);
            require(audio.submit(cue).empty(),"Script voice control failed");
        };
        const auto pull=[](GameAudio& audio,std::size_t frames) {
            std::vector<std::int16_t> pcm(frames*2);audio.pull(pcm.data(),frames);return pcm;
        };
        GameAudio legacy(temp.root);voice(legacy,0,"aa_voice");voice(legacy,2,"aa_effect",true);
        require(legacy.state().voices[0].active && legacy.state().voices[2].active,"Unconfigured game lost its existing mix");

        temp.text("init/game.xtx","checkSameCharaMustChannel1 0\n");
        GameAudio paired(temp.root);voice(paired,0,"aa_voice");voice(paired,3,"aa_effect",true);
        require(paired.state().voices[3].active,"Paired policy stopped an unpaired effect");
        voice(paired,1,"AA_voice");
        require(!paired.state().voices[3].active && paired.pc_state().voices[3][0]==1,"Paired main voice did not interrupt its looping effect");

        temp.text("init/game.xtx","checkSameCharaMustChannel1 1\nplayLoadVoiceFlag 3\nsaveLog 0\n");
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.audio().state().voices[0].active &&
            !game.audio().state().voices[2].active,"Scripted effect was audible alongside its same-character line");
        nnn::audio::Settings audio_options;audio_options.directsound_gain=!game.runtime()->routing().use_xaudio2;
        GameAudio main_only(temp.root,audio_options);main_only.set_volumes(80,80,game.audio().state().voices[0].volume,80);
        voice(main_only,0,"aa_voice");
        require(pull(game.audio(),4)==pull(main_only,4),"Waiting effect leaked into the active dialogue's PCM");
        game.step_frame(0);
        require(game.audio().state().voices[2].active && !game.audio().state().voices[2].looping &&
            game.audio().state().voices[2].source_frame==0,"Dialogue tick did not start the waiting one-shot from its beginning");
        pull(game.audio(),4);game.step_frame(0);
        require(!game.audio().state().voices[2].active,"A completed queued one-shot restarted");

        GameAudio audio(temp.root);
        voice(audio,3,"bb_effect",true);voice(audio,0,"aa_voice");
        voice(audio,3,"AA_effect",true,false,{},4,-6);
        require(audio.state().voices[3].name=="bb_effect", "An eligible different-character effect was cut off before replacement");
        control(audio,nnn::audio::next_fade_voice,{5});control(audio,nnn::audio::volume_voice,{3,-18});
        const auto pending=audio.pc_state();
        require(pending.voice_names[3]=="aa_effect" && pending.voices[3][0]==1 && pending.voices[3][1]==4 &&
            pending.voices[3][2]==-18 && pending.voice_exist_count[3]==2,"New waiting effect did not own the exported channel work");
        nnn::snapshot::Writer snapshot;audio.save_snapshot(snapshot);
        nnn::snapshot::Reader inspection(snapshot.bytes);GameAudio::inspect_snapshot(inspection);
        nnn::snapshot::Reader in(snapshot.bytes);GameAudio restored(temp.root);restored.load_snapshot(in);
        require(in.remaining()==0 && restored.state().voices[3].name=="bb_effect" &&
            restored.pc_state().voices==pending.voices,"Restored native audio lost the running and waiting effects");
        pull(restored,4);restored.advance_script_voices();
        require(restored.state().voices[3].name=="aa_effect" && restored.state().voices[3].source_frame==0 &&
            !restored.state().voices[3].fading,"Waiting effect failed to replace the old PCM or reused NEXTFADE");
        pull(restored,2);voice(restored,0,"aa_voice");
        require(!restored.state().voices[3].active && restored.pc_state().voices[3][0]==1,"New dialogue lost a previously playing effect's loop");
        pull(restored,4);restored.advance_script_voices();
        require(restored.state().voices[3].source_frame==0 && restored.state().voices[3].looping,"Interrupted loop did not restart from the beginning");
        voice(restored,3,"aa_effect",true,true);pull(restored,2);voice(restored,3,"AA_effect",true,true,{},9,-9);
        voice(restored,0,"aa_voice");
        require(restored.state().voices[3].source_frame==2 && restored.pc_state().voices[3][1]==9,
            "No-wait same-name request restarted PCM, lost work, or joined the pool");

        audio.stop_script_audio();voice(audio,3,"bb_effect",true);voice(audio,0,"aa_voice");
        voice(audio,3,"aa_effect",true);voice(audio,0,"aa_voice");
        require(!audio.state().voices[3].active,"Repeated dialogue did not check the effect slot's newest voice name");

        audio.stop_script_audio();voice(audio,3,"aa_effect",true,false,{},1,60);voice(audio,0,"aa_voice");
        audio.set_volumes(80,80,80,20);pull(audio,4);audio.advance_script_voices();
        require(audio.state().voices[3].volume==80 && audio.pc_state().voices[3][2]==60,
            "A clipped volume lost its original delta when the effect resumed at a lower category volume");
        audio.set_volumes(80,80,80,80);

        const auto restart=[&] {
            audio.stop_script_audio();voice(audio,0,"aa_voice");voice(audio,3,"aa_effect",true);
        };
        restart();control(audio,nnn::audio::volume_voice,{3,-100});
        require(audio.pc_state().voices[3][2]==0,"An inactive pooled effect accepted VOLUMEONLY");
        audio.set_character_volume(0,0,false);pull(audio,4);audio.advance_script_voices();
        audio.set_character_volume(0,0,true);audio.advance_script_voices();
        require(!audio.state().voices[3].active,"A pending effect ignored the live role switch or played after it was reenabled");
        restart();audio.suspend_script_audio();audio.advance_script_voices();
        require(pull(audio,1)==std::vector<std::int16_t>{0,0},"A waiting effect leaked into the menu");
        audio.restart_loop_script_audio();
        require(audio.state().voices[3].looping && audio.state().voices[3].source_frame==0,"Resuming the menu discarded its pending loop");
        audio.advance_script_voices();
        require(audio.state().voices[3].looping,"The first resumed story tick lost its loop");
        restart();voice(audio,3,nullptr);pull(audio,4);audio.advance_script_voices();
        require(!audio.state().voices[3].active && audio.pc_state().voices[3][0]==0,"Explicit VOICE stop left the old pending effect armed");
        restart();voice(audio,3,"bb_effect",true,false,{true,false,false,false});pull(audio,4);audio.advance_script_voices();
        require(!audio.state().voices[3].active && audio.pc_state().voice_exist_count[3]==0,"Skip restored a cancelled pending effect");
        restart();voice(audio,3,"bb_effect",true);pull(audio,4);audio.advance_script_voices();
        require(audio.state().voices[3].name=="bb_effect","Replacement left the old waiting effect eligible to play");
    });
    suite.test("muted voices retain the same PC role-adjusted replay parameters",[]{
        Model model;model.code.end();TempGame temp(model);
        temp.text("spt/charaname.xtx","0,header\naa,Character\n");
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        nnn::SystemEvent voice;voice.opcode=nnn::audio::voice;voice.text="aa_voice";voice.parameters={0,0,-3,0};
        nnn::audio::GameAudio reference(temp.root);reference.set_character_slider("aa",-4);
        require(reference.submit(voice).empty(),"reference voice failed");
        const auto expected=reference.pc_state();require(expected.voices[0][2]!=-3,"fixture omitted character gain");
        for (const bool role_muted:{false,true}) {
            nnn::audio::GameAudio muted(temp.root);
            if(role_muted)muted.set_character_volume(0,-4,false);
            else {
                nnn::RuntimeParameters params;params.set(nnn::NNNPARAM_VOICESWITCH,0);muted.apply_runtime_parameters(params);
                muted.set_character_slider("aa",-4);
            }
            require(muted.submit(voice).empty() && !muted.state().voices[0].active,"muted voice unexpectedly played");
            const auto actual=muted.pc_state();
            require(actual.voices[0]==expected.voices[0] && actual.voice_names[0]==expected.voice_names[0] &&
                actual.voice_exist_count[0]==2,"muted voice lost its role-adjusted PC replay state");
        }
        voice.text="aa_missing";
        require(!reference.submit(voice).empty() && reference.pc_state().voices[0][2]==expected.voices[0][2] &&
            !reference.state().voices[0].active,"missing voice lost the original role-adjusted gain");
        voice.text="aa_voice";voice.parameters[2]=expected.voices[0][2];
        require(reference.submit_pc_voice(voice).empty() && reference.pc_state().voices[0][2]==expected.voices[0][2],
            "PC restore applied the saved character adjustment twice");
    });
    suite.test("backlog replay leaves script loops available to restart",[]{
        Model m;m.code.end();TempGame temp(m);
        temp.text("spt/selist.xtx","sample\n");
        temp.write("vaw/se/sample.vaw",pcm_vaw(1,44100,8,{148,158,168,178}));
        temp.write("cdvaw/lo/loop.vaw",pcm_vaw(1,44100,8,{152,162,172,182}));
        temp.write("cdvaw/li/line.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        nnn::audio::GameAudio audio(temp.root);
        nnn::SystemEvent se,voice;
        se.opcode=nnn::audio::sound;se.parameters={0,0,0,1};
        voice.opcode=nnn::audio::voice;voice.text="loop";voice.parameters={0,0,0,1};
        require(audio.submit(se).empty() && audio.submit(voice).empty(),"start script loops");
        std::array<std::int16_t,2> opening{},output{};
        audio.pull(opening.data(),1);
        require(opening[0]!=0,"script loops silent");
        se.parameters={0,1};voice.parameters={0,1};
        require(audio.submit(se).empty() && audio.submit(voice).empty(),"start one-shot tracks");
        audio.suspend_script_audio();
        audio.pull(output.data(),1);
        require(output[0]==0 && output[1]==0,"script audio leaked into backlog");
        require(audio.replay_backlog_voice("line").empty(),"replay backlog voice");
        audio.pull(output.data(),1);
        require(output[0]!=0,"backlog replay silent");
        nnn::snapshot::Writer snapshot;
        audio.save_snapshot(snapshot);
        nnn::snapshot::Reader reader(snapshot.bytes);
        nnn::audio::GameAudio restored(temp.root);
        restored.load_snapshot(reader);
        const auto saved=restored.state();
        require(reader.remaining()==0 && saved.sounds[0].looping && saved.voices[0].looping &&
            saved.sounds[0].source_frame==1 && saved.voices[0].source_frame==1,"snapshot lost suspended loops");
        audio.restart_loop_script_audio();
        audio.pull(output.data(),1);
        require(output==opening,"loop mix did not restart or backlog audio leaked");
        const auto state=audio.state();
        require(state.sounds[0].active && state.voices[0].active &&
            !state.sounds[1].active && !state.voices[1].active,"only script loops should restart");

        nnn::RuntimeParameters params;
        params.set(nnn::NNNPARAM_CONTINUEVOICESWITCH,1);
        audio.apply_runtime_parameters(params);
        voice.parameters={0,2,0,1};
        require(audio.submit(voice).empty(),"start effect voice");
        voice.parameters={-1,0};
        require(audio.submit(voice).empty() && audio.state().voices[0].active,"continue main voice across VOICE -1");
        voice.parameters={-1,2};
        require(audio.submit(voice).empty() && !audio.state().voices[2].active,"continue setting must not retain effect voice");
        params.set(nnn::NNNPARAM_CONTINUEVOICESWITCH,0);
        audio.apply_runtime_parameters(params);
        voice.parameters={-1,0};
        require(audio.submit(voice).empty() && !audio.state().voices[0].active,"stop main voice with continue disabled");
    });
    for(const bool kill:{false,true})suite.test(kill?"restrictions kill skip and gate clicks":"restrictions suppress effective skip without killing it",[kill]{
        Model m;m.message=true;m.code.number(0x33330058U,{1});m.code.number(0x33330059U,{1});
        m.code.voice();m.code.present(10);m.code.print(1);m.code.number(0x33330058U,{UINT32_MAX});
        m.code.number(0x33330059U,{UINT32_MAX});m.code.present(10);m.code.end();TempGame temp(m);
        if(kill)temp.text("init/game.xtx","cannotSkipCheckKillShift 1\n");
        scene::GameSession game(temp.root,test_options());game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,1);game.set_skip_active(true);
        require(game.step_frame(0).wait==scene::Wait::Draw,"region draw");auto r=game.script_restrictions();
        require(r.cannot_click==1&&r.cannot_skip==1&&r.auto_message==0&&r.option_off==0,"restriction values");
        require(game.skip_active()!=kill&&!game.skip_effective()&&!game.request_advance(),"restricted draw/skip");
        const auto log=game.audio().stats().log;require(log.size()==1&&log[0].action!="voice.skipped"&&!log[0].error.empty(),"restricted voice was skipped");
        require(game.step_frame(200).wait==scene::Wait::Dialogue,"region dialogue");game.set_text_length(5);
        require(!game.request_advance()&&game.visible_text()==0,"restricted text was completed");
        require(game.text_characters(0)==0&&!game.text_complete(),"CANNOTSKIP revealed the full line");
        game.text_characters(10000);require(game.text_complete()&&game.request_advance(),"completed restricted text");
        scene::InputState input;input.advance=true;require(game.step_frame(0,input).wait==scene::Wait::Draw,"post-region draw");
        r=game.script_restrictions();require(r.cannot_click==0&&r.cannot_skip==0&&game.request_advance(),"restrictions not cleared");
        require(game.skip_effective()==!kill,"raw skip not restored");
    });
    suite.test("frame sequence keeps dialogue across a wipe, a window change and read-only skip",[]{
        constexpr Word long_print=0x22220002U, start_message=0x3333001bU, cannot_skip=0x33330059U;
        Model model;model.message=true;model.message_text="Dialogue";
        model.code.number(effect,{0,54,0,100,100,100});
        model.code.print(1);
        model.code.number(effect,{0,54,0,200,200,200});
        model.code.number(0x33330011U,{});
        model.code.number(0x22220005U,{0,15});
        model.code.number(0x3333001cU,{2,3});
        model.code.image(29);
        model.code.number(effect,{29,0});
        model.code.present(2);
        model.code.number(clear_layer,{29});
        model.code.add({6,command,long_print,0,2,0});
        for (Word serial=3;serial<=8;++serial) {
            if (serial==8) model.code.number(cannot_skip,{1});
            model.code.number(start_message,{serial});
            model.code.print(serial);
        }
        model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 32\n");
        temp.text("init/printmessage.xtx","LPrintBGMode 2\nlprintBGMultiR 50\n");
        temp.write("spt/var2.fxf",{0x8e,0xf5});
        temp.write("dwq/red.dwq",asset("tiny_red"));
        scene::GameSession game(temp.root,test_options());
        const auto period=game.frame_ms();
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"opening PRINT");
        game.set_text_length(8);
        game.text_characters(10000);
        require(game.text_complete() && game.surface().rgb==Bytes{100,100,100},"opening frame");
        const auto capture=[](emberfall::render::Surface& source) {
            require(source.rgb==Bytes{100,100,100},"capture contains pending layers");
            source.rgb={40,60,80}; // Previous window and text, with the cursor omitted.
            return true;
        };
        scene::InputState click;click.advance=true;
        require(game.step_frame({period,period},click,capture).wait==scene::Wait::Overlap,"opening wipe");
        for (unsigned frame=0;frame<=15;++frame) {
            const unsigned alpha=frame*256U/15U;
            const auto mixed=[alpha](unsigned old) { return static_cast<Byte>((old*(256U-alpha)+200U*alpha+128U)/256U); };
            require(game.surface().rgb==Bytes{mixed(40),mixed(60),mixed(80)},"wipe pixels at frame "+std::to_string(frame));
            if (frame<15) require(game.step_frame(period).wait==(frame==14 ? scene::Wait::Running : scene::Wait::Overlap),
                "wipe endpoint must be observable before the next instruction");
        }
        for (int frame=0;frame<2;++frame) {
            require(game.step_frame(period).wait==scene::Wait::Draw,"artwork frame");
            require(game.layers()[29].enabled,"DRAW must retain layer 29");
            require(game.draw_message()==scene::DrawMessage::None,"DRAW must leave the window to layer 29");
            require(game.surface().rgb==Bytes{255,0,0},"DRAW did not show the window artwork");
        }
        const auto& long_line=game.step_frame(period);
        require(long_line.wait==scene::Wait::Dialogue && long_line.dialogue.layout_command==long_print &&
            !long_line.dialogue.window_visible && !game.layers()[29].enabled &&
            game.surface().rgb==Bytes{200,200,200},"LPRINT must replace the artwork in the same step");

        game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,nnn::NNNSKIPMODE_NORMAL);
        const auto group=long_line.dialogue.message_id&0xffff0000U;
        for (Word serial:{2U,3U,4U,5U,6U,8U}) game.runtime()->mark_read(group|serial);
        game.set_skip_active(true);
        for (Word serial=2;serial<=6;++serial) {
            const auto word=game.state().word;
            require(game.state().dialogue.sequence==serial && game.skip_effective(),"expected a read line");
            game.set_text_length(8);
            require(game.text_characters(0)==8 && game.visible_text()==8 && game.text_complete(),"skip left partial text");
            require(game.step_frame(period).word==word,"revealing skipped text advanced the script");
            game.surface(); // Observe the completed line before acknowledging it.
            require(game.step_frame(period,click).wait==scene::Wait::Dialogue && game.state().word!=word,"next dialogue");
        }
        for (Word serial:{7U,8U}) {
            if (serial==8) {
                game.set_skip_active(true);
                require(game.step_frame(period,click).wait==scene::Wait::Dialogue,"enter CANNOTSKIP region");
            }
            const auto word=game.state().word;
            game.set_text_length(8);
            require(game.state().dialogue.sequence==serial && !game.skip_effective() &&
                game.text_characters(0)==0 && !game.text_complete(),"skip bypassed unread or CANNOTSKIP text");
            require(game.step_frame(period).word==word,"blocked line advanced without input");
        }
    });
    suite.test("a PC save made during mute resumes the latest script BGM when unmuted",[]{
        Model model;model.message=true;
        model.code.number(nnn::audio::music,{1,0,0,0,0});
        model.code.print(1);
        model.code.number(nnn::audio::music,{2,0,0,0,0});
        model.code.print(2);
        model.code.end();
        TempGame temp(model);
        temp.text("spt/bgmlist.xtx","first,First\nsecond,Second\n");
        temp.write("wgq/first.wgq",read_file(fixtures/"assets/tone_first.wgq"));
        temp.write("wgq/second.wgq",read_file(fixtures/"assets/tone_second.wgq"));
        auto options=test_options();
        options.audio.default_music_fade_out=0;
        scene::GameSession game(temp.root,options);
        require(game.step_frame(0).wait==scene::Wait::Dialogue && game.audio().pc_state().music_number==0,
            "initial MUSIC did not play");
        require(game.audio().state().bgm.active,"first cue is silent");

        require(game.set_system_parameter(nnn::NNNPARAM_MUSICSWITCH,0),"mute music setting");
        scene::InputState click;click.advance=true;
        require(game.step_frame(game.frame_ms(),click).wait==scene::Wait::Dialogue,"second MUSIC not reached");
        const auto save=game.export_pc_save();
        require(scene::pc::parse_save(save).status.bgm_number==1,"PC save lost the muted cue");

        scene::GameSession restored(temp.root,options);
        require(restored.set_system_parameter(nnn::NNNPARAM_MUSICSWITCH,0),"apply reloaded global music setting");
        restored.restore_pc_save(save);
        std::array<std::int16_t,2048> pcm{};
        restored.audio().pull(pcm.data(),pcm.size()/2);
        require(std::all_of(pcm.begin(),pcm.end(),[](auto sample){return sample==0;}) &&
            restored.audio().pc_state().music_number==1,"loading a muted game must retain the cue without playing it");

        require(restored.set_system_parameter(nnn::NNNPARAM_MUSICSWITCH,1),"unmute restored music");
        require(restored.step_frame(restored.frame_ms()).wait==scene::Wait::Dialogue,"unmute advanced the script");
        require(restored.audio().state().bgm.active && restored.audio().state().bgm.name=="second",
            "unmute must play the cue saved by the script");
        restored.audio().pull(pcm.data(),pcm.size()/2);
        require(std::any_of(pcm.begin(),pcm.end(),[](auto sample){return sample!=0;}),"the restored BGM is silent");
    });
    suite.test("Ctrl gates speech during CANNOTSKIP without advancing the text",[]{
        Model m;m.message=true;m.code.number(0x33330059U,{1});m.code.voice();
        m.code.print(1);m.code.number(0x3333001bU,{2});m.code.voice();m.code.print(2);m.code.end();
        TempGame temp(m);
        temp.write("cdvaw/aa/aa_voice.vaw",pcm_vaw(1,44100,8,{188,198,208,218}));
        scene::InputState advance;advance.advance=true;
        for (const auto mode : {nnn::NNNSKIPMODE_NORMAL,nnn::NNNSKIPMODE_ALL}) {
            scene::GameSession game(temp.root,test_options());
            game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,mode);game.set_ctrl_skip(true);
            require(game.step_frame(0).wait==scene::Wait::Dialogue&&!game.skip_effective(),
                "Ctrl bypassed CANNOTSKIP");
            const auto log=game.audio().stats().log;
            require(log.size()==1&&log[0].error.empty()&&
                (log[0].action=="voice.skipped")== (mode==nnn::NNNSKIPMODE_ALL),
                "Ctrl ignored the selected read-only or all-lines voice policy");
            if (mode==nnn::NNNSKIPMODE_ALL) game.set_ctrl_skip(false);
            require(game.step_frame(0,advance).wait==scene::Wait::Dialogue,"manual dialogue advance failed");
            const auto released=game.audio().stats().log;
            require(released.size()==2&&released[1].error.empty()&&released[1].action!="voice.skipped",
                "Ctrl release or the next unread STARTMESSAGE left speech gated");
        }
        temp.text("init/game.xtx","cannotSkipCheckKillShift 1\n");
        scene::GameSession game(temp.root,test_options());
        game.set_system_parameter(nnn::NNNPARAM_SKIPMODE,nnn::NNNSKIPMODE_ALL);game.set_ctrl_skip(true);
        require(game.step_frame(0).wait==scene::Wait::Dialogue&&game.audio().stats().log.front().action!="voice.skipped",
            "CANNOTSKIP's kill-shift option did not clear the PC skip flag");
    });
    suite.test("script AUTOMESSAGE gates input and controls timer",[]{
        Model m;m.message=true;m.code.number(0x33330057U,{1});m.code.print(1);
        m.code.number(0x33330057U,{UINT32_MAX});m.code.present();m.code.end();TempGame temp(m);
        temp.text("init/printmessage.xtx","autoMessageLastWait 100\nautoMessageWaitVoiceFlag 0\n");
        scene::GameSession game(temp.root,test_options());require(game.step_frame(0).wait==scene::Wait::Dialogue,"auto dialogue");
        require(game.script_restrictions().auto_message==1&&!game.options_enabled(),"automatic options");
        game.set_text_length(0);require(!game.request_advance(),"automatic click");
        require(!game.auto_ready(100,true)&&game.auto_ready(0,true),"automatic wait");
        scene::InputState input;input.advance=true;require(game.step_frame(0,input).wait==scene::Wait::Draw,"automatic exit");
        require(game.options_enabled()&&game.script_restrictions().auto_message==0,"automatic restriction not cleared");
    });
    suite.test("script auto timer waits for both elapsed text and voice boundaries",[]{
        BehaviorConfig config;std::ofstream out(config.root/"init/printmessage.xtx",std::ios::binary);
        out<<"autoMessageLastWait 100\nautoMessageWaitVoiceFlag 1\nautoMessageVoiceLastWait 50\nnoVoiceLastWait 100\n";out.close();
        nnn::RuntimeParameters parameters;nnn::PlayerBehavior behavior(parameters,config.root);
        behavior.begin_line(true,200);behavior.set_text_length(1);
        require(!behavior.auto_ready(100,false,true),"voice timer before text");
        behavior.text_characters(10000);require(!behavior.auto_ready(10,true,true),"last character delay");
        require(!behavior.auto_ready(100,true,true),"wait before threshold");
        require(!behavior.auto_ready(39,true,true),"voice before boundary");
        require(behavior.auto_ready(1,true,true),"voice boundary");
        parameters.set(nnn::NNNPARAM_AUTOMODE,1);behavior.begin_line(false,0);behavior.set_text_length(0);
        require(!behavior.auto_ready(99,true)&&behavior.auto_ready(1,true),"normal auto timing changed");
    });
    suite.test("message CPS is invariant to frame partition and retains fractional carry",[]{
        BehaviorConfig config;nnn::RuntimeParameters parameters;parameters.set(nnn::NNNPARAM_MESSAGESPEED,0);
        nnn::PlayerBehavior whole(parameters,config.root),split(parameters,config.root);
        whole.begin_line(false,0);split.begin_line(false,0);whole.set_text_length(1000);split.set_text_length(1000);
        require(whole.characters_per_second()==20U,"authored normal CPS was not loaded");
        std::uint32_t partitioned=0;
        for(const std::uint32_t dt:{7U,13U,17U,31U,101U,223U,307U,300U})partitioned+=split.text_characters(dt);
        require(whole.text_characters(999)==19U&&partitioned==19U&&whole.visible_text()==split.visible_text(),"frame boundaries lost fractional characters");
        require(whole.text_characters(1)==1U&&split.text_characters(1)==1U&&split.visible_text()==20U,"999ms carry was discarded");
        split.text_characters(49);split.begin_line(false,0);split.set_text_length(1000);
        require(split.text_characters(49)==0U&&split.text_characters(1)==1U,"new line retained old fractional carry");
    });
    suite.test("first advance reveals native text and second advance leaves the line",[]{
        BehaviorConfig config;nnn::RuntimeParameters parameters;parameters.set(nnn::NNNPARAM_MESSAGESPEED,0);
        nnn::PlayerBehavior behavior(parameters,config.root);behavior.begin_line(false,0);
        require(!behavior.request_advance(),"unknown text length advanced");behavior.set_text_length(9);
        require(behavior.text_characters(100)==2U&&behavior.visible_text()==2U&&!behavior.text_complete(),"partial reveal setup");
        require(!behavior.request_advance()&&behavior.visible_text()==9U&&behavior.text_complete(),"first advance skipped partially revealed text");
        require(behavior.request_advance()&&behavior.visible_text()==9U,"second advance failed after native completion");
    });
    suite.test("Auto starts spending wait on the frame after the last character",[]{
        BehaviorConfig config;nnn::RuntimeParameters parameters;
        parameters.set(nnn::NNNPARAM_AUTOMODE,1);parameters.set(nnn::NNNPARAM_AUTOSPEEDSLIDER,0);
        nnn::PlayerBehavior behavior(parameters,config.root);behavior.begin_line(false,0);behavior.set_text_length(1);
        require(behavior.auto_remaining_ms()==100&&!behavior.auto_ready(999,true),"frontend completion overrode unfinished native text");
        require(behavior.text_characters(9)==1U&&behavior.text_complete(),"last-character frame setup");
        require(!behavior.auto_ready(9,true)&&behavior.auto_remaining_ms()==100,"last-character frame consumed Auto wait");
        require(behavior.text_characters(40)==0U&&!behavior.auto_ready(40,false)&&behavior.auto_remaining_ms()==60,"first completed-at-entry frame timing");
        require(behavior.text_characters(59)==0U&&!behavior.auto_ready(59,false)&&behavior.auto_remaining_ms()==1,"Auto completed early");
        require(behavior.text_characters(1)==0U&&behavior.auto_ready(1,false)&&behavior.auto_remaining_ms()==0,"Auto did not complete at the exact source wait");
    });
    suite.test("unset PC Auto slider keeps gradual text reveal",[]{
        BehaviorConfig config;nnn::RuntimeParameters parameters;
        parameters.set(nnn::NNNPARAM_MESSAGESPEED,1);
        parameters.set(nnn::NNNPARAM_AUTOMODE,1);
        nnn::PlayerBehavior behavior(parameters,config.root);
        behavior.begin_line(false,0);behavior.set_text_length(40);
        require(parameters.get(nnn::NNNPARAM_AUTOSPEEDSLIDER)==50,"Auto modified the PC setting");
        require(behavior.text_characters(20)==2U&&behavior.visible_text()==2U&&!behavior.text_complete(),
            "the unset Auto slider selected instant reveal");
        parameters.set(nnn::NNNPARAM_AUTOSPEEDSLIDER,4);
        require(behavior.text_characters(20)==200U&&behavior.text_complete(),"explicit fastest Auto setting did not apply");
    });
    suite.test("Classic uses the Auto slider for wait and message speed for reveal",[]{
        BehaviorConfig config;
        {
            std::ofstream out(config.root/"init/config.xtx",std::ios::binary);
            out<<"volumeNumber 8\nsoundBarFileName old_bar\nsoundVolumePrintX 360\n";
        }
        {
            std::ofstream out(config.root/"init/printmessage.xtx",std::ios::binary);
            out<<"customMessageSpeed 1\nmessageSpeed1 20\nmessageSpeed2 37\n"
                "noVoiceLastWait1 2000\nnoVoiceLastWait2 1000\nvoiceLastWait1 500\nvoiceLastWait2 200\n";
        }
        nnn::RuntimeParameters parameters;
        parameters.set(nnn::NNNPARAM_AUTOMODE,1);
        parameters.set(nnn::NNNPARAM_MESSAGESPEED,0);
        parameters.set(nnn::NNNPARAM_AUTOSPEEDSLIDER,1);
        const nnn::RuntimeContext runtime(config.root);
        nnn::PlayerBehavior legacy(parameters,config.root,runtime.legacy_volume_defaults());
        nnn::PlayerBehavior modern(parameters,config.root);
        legacy.begin_line(false,0);modern.begin_line(false,0);
        require(legacy.characters_per_second()==20U&&modern.characters_per_second()==20U,"Classic Auto slider changed the text reveal speed");
        require(legacy.auto_remaining_ms()==1000&&modern.auto_remaining_ms()==2000,"unvoiced Auto used the wrong wait index");
        legacy.begin_line(true,250);modern.begin_line(true,250);
        require(legacy.auto_remaining_ms()==450&&modern.auto_remaining_ms()==750,"voiced Auto used the wrong wait index");
    });
    suite.test("script message speed uses custom Auto table while Auto is off",[]{
        BehaviorConfig config;nnn::RuntimeParameters parameters;parameters.set(nnn::NNNPARAM_MESSAGESPEED,0);
        nnn::PlayerBehavior behavior(parameters,config.root);behavior.begin_line(false,0,2);behavior.set_text_length(1000);
        require(parameters.get(nnn::NNNPARAM_AUTOMODE)==0&&behavior.characters_per_second()==137U,"script override selected the normal table");
        require(behavior.text_characters(1000)==137U&&behavior.visible_text()==137U,"custom Auto override did not drive reveal");
        behavior.begin_line(false,0,0);behavior.set_text_length(1000);
        require(behavior.characters_per_second()==20U&&behavior.text_characters(1000)==20U,"script override leaked into the next ordinary line");
        require(parameters.get(nnn::NNNPARAM_MESSAGESPEED)==0&&parameters.get(nnn::NNNPARAM_AUTOMODE)==0,"script speed mutated global settings");
    });
    suite.test("shared read identities preserve script and message halves",[]{
        nnn::RuntimeContext context(fixtures);
        require(!context.is_read(0x00010007U),"new identity was read");
        require(context.mark_read(0x00010007U)&&context.mark_read(0x00010007U),"mark/idempotence failed");
        require(context.is_read(0x00010007U)&&!context.is_read(0x00020007U),"script identity collided");
        require(context.is_read(0x1234ffffU)&&context.mark_read(0x1234ffffU),"source untracked serial sentinel");
        require(context.snapshot_read()==std::vector<nnn::Word>{0x00010007U},"read snapshot contains duplicates/sentinel");
    });
    suite.test("read restore is bounded and rejects transactionally",[]{
        nnn::RuntimeContext context(fixtures);
        require(context.restore_read({7U,7U,0x10002U,0xffffU}),"bounded restore failed");
        const auto before=context.snapshot_read();
        require(before==std::vector<nnn::Word>{7U,0x10002U},"restore normalization");
        require(!context.restore_read(std::vector<nnn::Word>(nnn::RuntimeContext::max_read_messages+1U,1U)),"oversized restore accepted");
        require(context.snapshot_read()==before,"failed restore changed committed read state");
    });
    suite.test("fork isolates candidate reads parameters and transient modes",[]{
        nnn::RuntimeContext context(fixtures);context.mark_read(10U);context.set_skip_active(true);
        context.set_mode(nnn::RuntimeMode::Title);context.set_return_mode(nnn::RuntimeMode::PrintMessage);
        const auto candidate=context.fork();
        require(candidate->is_read(10U)&&candidate->skip_active()&&candidate->mode()==4&&candidate->return_mode()==10,"fork omitted owner state");
        candidate->mark_read(11U);candidate->set_skip_active(false);candidate->set_mode(nnn::RuntimeMode::Config);
        candidate->set_system_parameter(nnn::NNNPARAM_AUTOMODE,1);
        require(!context.is_read(11U)&&context.skip_active()&&context.mode()==4,"candidate polluted committed context");
        require(context.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==0,"candidate parameter mutation escaped");
    });
    suite.test("normal skip stops on unread dialogue without marking it",[]{
        nnn::RuntimeContext context(fixtures);context.mark_read(12U);context.set_skip_active(true);
        require(context.check_dialogue_skip(12U),"read dialogue stopped normal skip");
        require(!context.check_dialogue_skip(13U)&&!context.skip_active()&&!context.is_read(13U),"unread dialogue skip rule");
        context.set_system_parameter(nnn::NNNPARAM_SKIPMODE,nnn::NNNSKIPMODE_ALL);context.set_skip_active(true);
        require(context.check_dialogue_skip(13U)&&!context.is_read(13U),"all-skip marked or rejected unread line");
    });
    suite.test("choice confirmation uses source210211 polarity",[]{
        nnn::RuntimeContext context(fixtures);
        for(const nnn::Value auto_off:{0,1})for(const nnn::Value skip_off:{0,1}){
            context.update_system_parameters({{nnn::NNNPARAM_AUTOMODE,1},{nnn::NNNPARAM_AUTOCONTINUESWITCH,auto_off},{nnn::NNNPARAM_AUTOSKIPSWITCH,skip_off}});
            context.set_skip_active(true);context.complete_choice();
            require(context.get_system_parameter(nnn::NNNPARAM_AUTOMODE)==(auto_off?0:1),"choice Auto polarity");
            require(context.skip_active()==(skip_off==0),"choice Skip polarity");
        }
    });
    suite.test("platform skip is an optional command not a tick default",[]{
        emberfall::scene::InputState input;
        require(!input.skip.has_value(),"empty tick overwrites Core skip state");
        input.skip=false;require(input.skip.has_value()&&!*input.skip,"explicit off command lost");
        input.skip=true;require(input.skip.has_value()&&*input.skip,"explicit on command lost");
    });
    suite.test("public source-backed limits",[]{require(scene::first_layer==4&&scene::second_layer==5&&scene::nop_effect==0,"foreground/NOP contract");require(scene::max_dimension==2048&&scene::max_pixels==4194304&&scene::max_script_bytes==262144&&scene::max_name_bytes==255,"input limits");require(scene::max_resource_reads==8&&scene::max_resource_bytes==8388608&&scene::max_total_resource_bytes==16777216&&scene::max_decoded_pixels==8388608&&scene::max_callbacks==256&&scene::max_script_work==100000,"session limits");});
    suite.test("game assets preserve source mask presence",[]{
        Model m;m.code.image(4,1);m.code.image(5,2);m.code.present();m.code.end();TempGame temp(m);
        temp.text("spt/project.xtx","other\nsys\n");
        temp.write("dwq/red.dwq",read_file(fixtures/"../../../../core/tests/png/fixtures/rgb_1x1_red.dwq"));
        temp.write("dwq/green.dwq",asset("tiny_green"));
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Draw,"draw wait");
        require(game.layers()[4].texture&&!game.layers()[4].texture->has_mask,"RGB mask flag");
        require(game.layers()[5].texture&&game.layers()[5].texture->has_mask,"RGBA mask flag");
    });
    suite.test("script and resource determine red first frame",[]{Resources resources;const Model m=single();const auto result=run(m,resources);success(result,1,1,{255,0,0});require(result.layers_drawn==1&&result.resource_reads==1&&resources.keys==std::vector<std::string>{"red"},"red diagnostics");});
    suite.test("changing script resource key changes actual pixels",[]{Resources resources;success(run(single(2),resources),1,1,{0,255,0});require(resources.keys==std::vector<std::string>{"green"},"SPT did not control reader key");});
    suite.test("changing reader bytes for same key changes actual pixels",[]{Resources resources;resources.files["red"]=asset("tiny_green");success(run(single(),resources),1,1,{0,255,0});});
    suite.test("LOAD binding enables default NOP without SETEFFECT",[]{Model m;m.code.image(4);m.code.present();m.code.end();Resources resources;success(run(m,resources),1,1,{255,0,0});});
    suite.test("layer order is ascending, independent of LOAD and effect order",[]{Model m;m.code.image(5,2);m.code.image(4,1);m.code.number(effect,{5,0});m.code.number(effect,{4,0});m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,255,0});require(result.layers_drawn==2&&resources.keys==std::vector<std::string>{"green","red"},"load order or layer count");});
    suite.test("Source32 arithmetic retained at overlapping fractional alpha",[]{Model m;m.code.image(4,1);m.code.image(5,3);m.code.present();m.code.end();Resources resources;success(run(m,resources),1,1,{227,50,0});});
    suite.test("partial extents copy top-left and are not right-bottom corners",[]{Model m;m.code.image(4);m.code.place(4,1,1,1,1);m.code.present();m.code.end();Resources resources;resources.files["red"]=asset("lower");success(run(m,resources,3,3),3,3,{0,0,0,0,0,0,0,0,0,0,0,0,101,51,201,0,0,0,0,0,0,0,0,0,0,0,0});});
    suite.test("negative destination clips full source without scaling",[]{Model m;m.code.image(4);m.code.place(4,-1,-1,3,2);m.code.present();m.code.end();Resources resources;resources.files["red"]=asset("lower");success(run(m,resources,2,2),2,2,{11,151,61,11,151,61,0,0,0,0,0,0});});
    for(const Word extent:{0U,1U})suite.test("zero area extents accepted "+std::to_string(extent),[extent]{Model m;m.code.image(4);m.code.place(4,0,0,extent,0);m.code.present();m.code.end();Resources resources;success(run(m,resources),1,1,{0,0,0});});
    for(const std::int32_t x:{INT32_MIN,INT32_MAX})suite.test("extreme signed placement clips safely "+std::to_string(x),[x]{Model m;m.code.image(4);m.code.place(4,x,0,1,1);m.code.present();m.code.end();Resources resources;success(run(m,resources),1,1,{0,0,0});});
    suite.test("CLEARALLEFFECT produces fresh black frame",[]{Model m;m.code.image(4);m.code.image(5,2);m.code.number(clear_all,{});m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,0,0});require(result.layers_drawn==0&&result.resource_reads==2,"clear refunded/unbound incorrectly");});
    suite.test("CLEAREFFECTLAYER only removes selected foreground",[]{Model m;m.code.image(4);m.code.image(5,2);m.code.number(clear_layer,{5});m.code.present();m.code.end();Resources resources;success(run(m,resources),1,1,{255,0,0});});
    suite.test("CLEAREFFECTLAYER single image leaves black",[]{Model m;m.code.image(4);m.code.number(clear_layer,{4});m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,0,0});require(result.layers_drawn==0,"cleared layer still presented");});
    suite.test("LOAD after clear resets rectangles and rereads",[]{Model m;m.code.image(4);m.code.place(4,1,0,1,1);m.code.number(clear_layer,{4});m.code.image(4,2);m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,255,0});require(result.resource_reads==2,"clear/load did not reread");});
    suite.test("repeated LOAD always rereads and replaces image",[]{Model m;m.code.image(4);m.code.image(4);m.code.present();m.code.end();Resources resources;int calls=0;auto reader=[&](const std::string& key,Bytes& bytes){require(key=="red","key changed");bytes=asset(++calls==1?"tiny_red":"tiny_green");return true;};auto result=scene::first_frame(script(m),reader,1,1);success(result,1,1,{0,255,0});require(calls==2&&result.resource_reads==2&&result.decoded_pixels==2,"repeat charges/cache");});
    for(const Word value:{1U,UINT32_MAX,0x80000000U})suite.test("first nonzero signed DRAW retained "+std::to_string(value),[value]{Model m;m.code.image(4);Word pc=m.code.present(value);m.code.image(5,2);m.code.number(effect,{4,1});m.code.end();Resources resources;resources.files.erase("green");auto result=run(m,resources);success(result,1,1,{255,0,0});require(result.draw_pc==pc&&bits(result.draw_value)==value&&resources.keys.size()==1,"first-DRAW boundary/PC/value");});
    suite.test("STORYNAME raw metadata is copied and truncated at62 bytes",[]{Model m;m.strings[0]=std::string(61,'s')+std::string("\x82\xa0",2);m.code.story();m.code.image(4);m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{255,0,0});require(result.story_name==m.strings[0].substr(0,62),"story bytes/codepoint altered");});
    for(const std::string& key:{std::string("raw\\\x82\xa0",6),std::string(255,'k')})suite.test("reader receives exact opaque key bytes length "+std::to_string(key.size()),[key]{Model m=single();m.strings[1]=key;Resources resources;resources.files[key]=asset("tiny_red");success(run(m,resources),1,1,{255,0,0});require(resources.keys==std::vector<std::string>{key},"reader key normalized/transcoded");});
    for(const std::string& key:{std::string(),std::string(256,'k')})suite.test("invalid resource key rejected before reader "+std::to_string(key.size()),[key]{Model m=single();m.strings[1]=key;Resources resources;failure(run(m,resources));require(resources.keys.empty(),"invalid key reached reader");});
    suite.test("no prior invocation state or pixels retained",[]{Resources resources;auto first=run(single(),resources);success(first,1,1,{255,0,0});Model blank;blank.code.present();blank.code.end();success(run(blank,resources),1,1,{0,0,0});require(first.surface.rgb==Bytes{255,0,0},"returned pixels borrowed from next session");});
    suite.test("missing resource fails with no pixels",[]{Resources resources;resources.files.clear();failure(run(single(),resources));require(resources.keys.size()==1,"missing read absent");});
    suite.test("reader false ignores supplied output bytes",[]{auto reader=[](const std::string&,Bytes& bytes){bytes=asset("tiny_red");return false;};failure(scene::first_frame(script(single()),reader,1,1));});
    for(const bool standard:{false,true})suite.test(std::string("reader exception contained ")+(standard?"standard":"nonstandard"),[standard]{auto reader=[standard](const std::string&,Bytes&)->bool{if(standard)throw std::runtime_error("reader failure");throw 7;};failure(scene::first_frame(script(single()),reader,1,1));});
    suite.test("empty Reader fails cleanly on LOAD",[]{failure(scene::first_frame(script(single()),scene::Reader{},1,1));});
    for(const int variant:{0,1,2})suite.test("invalid resource rejected "+std::to_string(variant),[variant]{Resources resources;if(variant==0)resources.files["red"].clear();else if(variant==1)resources.files["red"].back()^=1;else resources.files["red"]={1,2,3};failure(run(single(),resources));});
    suite.test("nonzero PNG cut margins explicitly unsupported",[]{Resources resources;auto bytes=asset("lower");le32(bytes,16,1);resources.files["red"]=bytes;failure(run(single(),resources));});
    suite.test("resource advertised dimension product checked before decode",[]{Resources resources;auto bytes=asset("tiny_red");le32(bytes,36,UINT32_MAX);le32(bytes,40,UINT32_MAX);resources.files["red"]=bytes;failure(run(single(),resources));});
    suite.test("resource per-read encoded size bounded",[]{Resources resources;resources.files["red"].resize(scene::max_resource_bytes+1U,0);failure(run(single(),resources));});
    suite.test("cumulative encoded bytes charged across repeated loads and clear",[]{Resources resources;resources.files["red"]=metadata_heavy();Model m;for(int i=0;i<3;++i){m.code.image(4);m.code.number(clear_all,{});}m.code.present();m.code.end();auto result=run(m,resources);failure(result);require(resources.keys.size()==3&&result.resource_bytes<=scene::max_total_resource_bytes,"encoded budget refunded or not cumulative");});
    suite.test("large valid resource preflight succeeds within pixel limit",[]{Resources resources;resources.files["red"]=asset("large_black_2048");success(run(single(),resources),1,1,{0,0,0});});
    suite.test("cumulative decoded pixels charged again after clear",[]{Resources resources;resources.files["red"]=asset("large_black_2048");Model m;for(int i=0;i<3;++i){m.code.image(4);m.code.number(clear_layer,{4});}m.code.present();m.code.end();auto result=run(m,resources);failure(result);require(resources.keys.size()==3&&result.decoded_pixels<=scene::max_decoded_pixels,"decoded pixel budget refunded");});
    suite.test("eight Reader attempts are allowed",[]{Model m;for(int i=0;i<8;++i){m.code.image(4);m.code.number(clear_all,{});}m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,0,0});require(resources.keys.size()==8&&result.resource_reads==8,"read maximum");});
    suite.test("ninth Reader attempt rejected before call",[]{Model m;for(int i=0;i<9;++i){m.code.image(4);m.code.number(clear_all,{});}m.code.present();m.code.end();Resources resources;auto result=run(m,resources);failure(result);require(resources.keys.size()==8&&result.resource_reads<=8,"read budget reset/overrun");});
    suite.test("callback budget includes metadata and DRAW",[]{Model m;for(int i=0;i<256;++i)m.code.story();m.code.present();m.code.end();Resources resources;auto result=run(m,resources);failure(result);require(result.callbacks<=scene::max_callbacks,"callback budget overrun");});
    suite.test("255 metadata callbacks plus DRAW reaches exact budget",[]{Model m;for(int i=0;i<255;++i)m.code.story();m.code.present();m.code.end();Resources resources;auto result=run(m,resources);success(result,1,1,{0,0,0});require(result.callbacks==256,"callback limit off-by-one");});
    suite.test("VM work bounds internal control loop",[]{Model m;Word pc=m.code.add({4,control,0x55560020U,32});require(pc==32,"loop PC");m.code.registry={UINT32_MAX};m.code.end();Resources resources;auto result=run(m,resources);failure(result);require(result.script_work>0&&result.script_work<=scene::max_script_work&&resources.keys.empty(),"work loop unbounded");});
    suite.test("script END without DRAW has no frame",[]{Model m;m.code.end();Resources resources;failure(run(m,resources));});
    suite.test("bound image is not implicitly presented at END",[]{Model m;m.code.image(4);m.code.end();Resources resources;failure(run(m,resources));});
    suite.test("PRINT text callback explicitly fails first-frame host",[]{Model m;m.message=true;m.code.image(4);m.code.add({6,command,0x22220001U,0,1,0});m.code.present();m.code.end();Resources resources;failure(run(m,resources));});
    suite.test("DRAW0 explicitly rejected with no partial frame",[]{Model m;m.code.image(4);m.code.present(0);m.code.end();Resources resources;failure(run(m,resources));});
    for(const auto& dimensions:std::vector<std::pair<Word,Word>>{{0,1},{1,0},{2049,1},{1,2049},{UINT32_MAX,UINT32_MAX}})suite.test("invalid output dimensions "+std::to_string(dimensions.first)+"x"+std::to_string(dimensions.second),[dimensions]{Resources resources;failure(run(single(),resources,dimensions.first,dimensions.second));require(resources.keys.empty(),"invalid canvas reached reader");});
    suite.test("maximum2048 canvas is bounded and accepted",[]{Model m;m.code.present();m.code.end();Resources resources;auto result=run(m,resources,2048,2048);success(result,2048,2048,Bytes(2048U*2048U*3U,0));});
    suite.test("PC writer evidence determines system generation and independent okikae registration",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 32\n");
        const auto cache=temp.root/"init/emberfall-system.cfg";
        auto image=executable_save_fixture(32,32);
        std::copy_n("dummy",5,image.begin()+0x440);
        std::copy_n("face",4,image.begin()+0x460);
        system_save_names(image,2);
        temp.write("writer.exe",image);
        require(scene::GameSession::detect_pc_system_save_version(temp.root)==2,
            "the referenced Windows archive names identify the compiled generation");
        std::copy_n("okikae",6,image.begin()+0x480);
        temp.write("writer.exe",image);
        scene::GameSession old(temp.root,initialization_options());
        require(old.step_frame(0).wait==scene::Wait::Dialogue,"writer fixture did not reach the first line");
        const auto slot_without_replacements=old.export_pc_save();
        require(scene::pc::parse_save(slot_without_replacements).extensions.empty(),
            "32 layer slots cannot imply a text-replacement extension when the PC table ends at face");
        const auto exe_disabled=scene::GameSession::pc_save_configuration(temp.root,false);
        require(exe_disabled && exe_disabled->executable_okikae && !exe_disabled->okikae,
            "EXE evidence of an unused replacement table was reported as file analysis");
        auto without_analysis=initialization_options();
        without_analysis.analyze_executable=false;
        std::filesystem::remove(cache);
        manually_resolve_fixture_ext(temp,without_analysis);
        scene::GameSession file_only(temp.root,without_analysis);
        file_only.restore_pc_save(slot_without_replacements);
        require(scene::pc::parse_save(file_only.export_pc_save()).extensions.size()==1,
            "an imported slot changed the default registration of the replacement table");
        const auto file_enabled=scene::GameSession::pc_save_configuration(temp.root,false);
        require(file_enabled && !file_enabled->executable_okikae && file_enabled->okikae,
            "file-based replacement table selection was reported as executable analysis");
        std::filesystem::remove(cache);
        scene::GameSession newer(temp.root,initialization_options());
        require(newer.step_frame(0).wait==scene::Wait::Dialogue &&
            scene::pc::parse_save(newer.export_pc_save()).extensions.size()==1,
            "the registered replacement table is saved even when the game has never edited it");
        const auto exe_enabled=scene::GameSession::pc_save_configuration(temp.root,false);
        require(exe_enabled && exe_enabled->executable_okikae && exe_enabled->okikae,
            "EXE evidence of a registered replacement table was lost");

        temp.text("init/game.xtx","autoExtDataSub1 okikae\n");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        std::filesystem::remove(cache);
        manually_resolve_fixture_ext(temp,without_analysis);
        scene::GameSession declared(temp.root,without_analysis);
        require(declared.pc_save_layout().render_layers==16 && declared.step_frame(0).wait==scene::Wait::Dialogue,
            "explicit declaration fixture did not enter the classic story");
        const auto declared_slot=scene::pc::parse_save(declared.export_pc_save());
        require(!declared_slot.extensions.empty() && declared_slot.extensions.front().size()==
            scene::pc::okikae_count*scene::pc::okikae_width,
            "the explicit declaration did not write okikae without executable analysis");
    });
    suite.test("EXE V1 requires positive evidence and takes priority over the template",[]{
        TempGame temp(Model{});
        temp.text("init/game.xtx","scriptseVolumeUseFlag 1\n");
        temp.write("spt/var2.fxf",{0x8e,0xf5});
        temp.write("sav/sysfile3.org",system_template_fixture(3));
        auto image=executable_save_fixture(32,32);
        system_save_names(image,1,false);
        system_save_names(image,3,false);
        temp.write("game.exe",image);
        require(!scene::pc::executable_save_layout(temp.root).system_save_version,
            "unreferenced names incorrectly identified a global save format");
        system_save_names(image,1);
        temp.write("game.exe",image);
        require(scene::GameSession::pc_system_save_format(temp.root,true)==std::array<int,2>{1,0},
            "V1 direct stores did not override the template and configuration");
        const auto first=scene::GameSession::pc_save_configuration(temp.root,false);
        require(first && first->system_save_source==static_cast<int>(scene::pc::SystemSaveSource::Executable),
            "EXE source was not cached");

        system_save_names(image,2);
        temp.write("game.exe",image);
        require(scene::GameSession::pc_system_save_format(temp.root,true)==std::array<int,2>{1,0},
            "a later launch re-analyzed the EXE despite the valid configuration");
        const auto refreshed=scene::GameSession::pc_save_configuration(temp.root,true);
        require(refreshed && refreshed->system_save_version==3 &&
            refreshed->system_save_source==static_cast<int>(scene::pc::SystemSaveSource::Template),
            "conflicting EXE evidence did not fall back to the template on regeneration");
    });
    suite.test("PC global templates validate layout and match the game edition",[]{
        Model model;model.code.end();
        for (const int version:{1,2,3}) {
            TempGame temp(model);temp.write("fixture.exe",executable_save_fixture(32,32));
            const bool trial=version==2;
            temp.text("init/game.xtx",trial ? "taikenflag 1\n" : "");
            const std::string base=trial ? "tsysfile" : "sysfile";
            const std::string template_file="sav/"+base+(version==1 ? "" : std::to_string(version))+".org";
            temp.write(template_file,system_template_fixture(version));
            const std::string mislabeled=base+(version==3 ? "2" : "3");
            temp.write("sav/"+mislabeled+".org",system_template_fixture(version));
            if (trial) temp.write("sav/sysfile.org",system_template_fixture(1));
            require(scene::GameSession::pc_system_save_format(temp.root,false)==std::array<int,2>{version,trial?1:0},
                "the valid template did not determine version and edition");
            const auto profile=scene::GameSession::pc_save_configuration(temp.root,false);
            require(profile && profile->system_save_source==static_cast<int>(scene::pc::SystemSaveSource::Template),
                "a valid template with a mislabeled neighbor did not get recorded as the source");
            const std::string replacement="sav/"+base+(version==1 ? "2" : "")+".org";
            temp.write(replacement,system_template_fixture(version==1 ? 2 : 1));
            auto options=initialization_options();options.analyze_executable=false;
            manually_resolve_fixture_ext(temp,options);
            scene::GameSession reopened(temp.root,options);
            require(reopened.runtime()->defaults_source()==temp.root/template_file,
                "runtime defaults scanned other template versions instead of using the cached format");
            require(scene::GameSession::pc_system_save_format(temp.root,true)==std::array<int,2>{version,trial?1:0},
                "new templates changed the chosen version on a subsequent launch");
        }
    });
    suite.test("Legacy layout remains authoritative until manual regeneration",[]{
        TempGame temp(Model{});
        temp.text("init/game.xtx","layerExpand 32\nscriptseVolumeUseFlag 0\n");
        temp.write("spt/var2.fxf",{0x8e,0xf5});
        temp.write("sav/sysfile2.org",system_template_fixture(2));
        temp.text("init/emberfall-system.cfg","emberfall_system 1\nfile_layer_records 16\nfile_message_width 256\n"
            "file_status_bytes 7088\nfile_okikae 0\nfile_system_save_version 1\nexe_analyzed 0\n");
        const auto before=scene::GameSession::pc_save_configuration(temp.root,false);
        require(before && before->system_save_version==1 && before->layer_records==16,
            "inspecting the old config performed initialization or lost story fields");
        require(scene::GameSession::pc_system_save_format(temp.root,false)==std::array<int,2>{1,0},
            "upgrading the old config did not resolve the missing system version");
        const auto upgraded=scene::GameSession::pc_save_configuration(temp.root,false);
        require(upgraded && upgraded->layer_records==16 && upgraded->message_width==256 && !upgraded->okikae &&
            upgraded->system_save_source==static_cast<int>(scene::pc::SystemSaveSource::GameFiles),
            "upgrading the global format replaced cached story fields");
        std::filesystem::remove(temp.root/"sav/sysfile2.org");
        temp.write("sav/sysfile.sav",system_template_fixture(1));
        const auto files=scene::GameSession::pc_save_configuration(temp.root,true);
        require(files && files->system_save_version==3 &&
            files->system_save_source==static_cast<int>(scene::pc::SystemSaveSource::GameFiles),
            "the presence of scriptseVolumeUseFlag 0 did not select V3 or a live save overrode initialization");
        temp.text("init/game.xtx","layerExpand 32\n");
        const auto extended=scene::GameSession::pc_save_configuration(temp.root,true);
        require(extended && extended->system_save_version==2,"expanded game without the flag did not select V2");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        temp.text("init/game.xtx","varType 0\nscriptseVolumeUseFlag 0\n");
        const auto classic=scene::GameSession::pc_save_configuration(temp.root,true);
        require(classic && classic->system_save_version==1,"explicit classic variables did not take priority");
    });
    suite.test("Player sessions keep the resolved save format when the configuration cannot be written",[]{
        Model model;model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 32\nscriptseVolumeUseFlag 0\n");
        temp.write("spt/var2.fxf",{0x8e,0xf5});
        std::filesystem::create_directory(temp.root/"init/emberfall-system.cfg");
        auto options=initialization_options();
        temp.write("fixture.exe",executable_save_fixture(32,32));
        scene::GameSession first(temp.root,options);
        require(first.pc_system_save_format()==std::array<int,2>{3,0} && first.pc_save_layout().layer_records==32 &&
            !scene::GameSession::pc_save_configuration(temp.root,false),"failed write did not leave the format usable");

        temp.text("init/game.xtx","layerExpand 16\n");
        std::filesystem::remove(temp.root/"spt/var2.fxf");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        const auto context=first.runtime_ref();
        auto resumed=options;
        resumed.runtime=context.runtime->fork();
        resumed.save_layout=context.save_layout;
        scene::GameSession same_run(temp.root,resumed);
        require(same_run.pc_system_save_format()==std::array<int,2>{3,0} && same_run.pc_save_layout().layer_records==32 &&
            same_run.runtime_ref().save_layout==context.save_layout,"an active player re-evaluated its save format");

        std::filesystem::remove(temp.root/"fixture.exe");
        scene::GameSession next_run(temp.root,options);
        require(next_run.pc_system_save_format()==std::array<int,2>{1,0} && next_run.pc_save_layout().layer_records==16,
            "the missing configuration was not reconsidered on a new player run");
    });
    suite.test("script byte maximum exact accepted without executing tail",[]{Model m;m.strings={"s"};m.code.present();for(int i=0;i<21818;++i)m.code.add({3,control,0x55560001U});m.code.end();auto bytes=script(m);require(bytes.size()==scene::max_script_bytes,"script boundary construction");Resources resources;success(scene::first_frame(bytes,resources.reader(),1,1),1,1,{0,0,0});});
    suite.test("script byte maximum plus1 rejected",[]{Resources resources;Bytes bytes(scene::max_script_bytes+1U,0);failure(scene::first_frame(bytes,resources.reader(),1,1));require(resources.keys.empty(),"oversized script read resources");});
    for(const Word layer:{0U,3U,6U,UINT32_MAX,0x7fffffffU})suite.test("excluded LOAD layer "+std::to_string(layer),[layer]{Model m;m.code.image(layer);m.code.present();m.code.end();Resources resources;failure(run(m,resources));require(resources.keys.empty(),"excluded layer read bytes");});
    for(const Word code:{effect,rect})suite.test("unbound layer event rejected "+std::to_string(code),[code]{Model m;if(code==effect)m.code.number(code,{4,0});else m.code.place(4,0,0,1,1);m.code.present();m.code.end();Resources resources;failure(run(m,resources));});
    struct BadEvent{const char* name;std::function<void(Code&)> add;};
    const std::vector<BadEvent> bad{
        {"PRELOAD",[](Code& c){c.image(4,1,preload);}},
        {"OVERRAP",[](Code& c){c.number(0x22220005U,{0,1});}},
        {"MAE1",[](Code& c){c.number(effect,{4,1});}},
        {"effect-minus1",[](Code& c){c.number(effect,{4,UINT32_MAX});}},
        {"NOP extra argument",[](Code& c){c.number(effect,{4,0,99});}},
        {"STARTKOMA",[](Code& c){c.number(0x3333001cU,{1});}},
        {"STARTMESSAGE",[](Code& c){c.number(0x3333001bU,{1});}},
        {"FILMNAME",[](Code& c){c.add({5,system_function,0x33330050U,1,0});}},
        {"user-command",[](Code& c){c.add({5,0x66660003U,1,0,0});}},
        {"variable callback",[](Code& c){c.add({4,0x66660005U,0,0x80000064U});}},
        {"unequal destination rectangles",[](Code& c){c.number(rect,{4,0,0,1,1,1,0,1,1});}},
        {"oversized extent",[](Code& c){c.place(4,0,0,2,1);}},
        {"negative extent",[](Code& c){c.place(4,0,0,UINT32_MAX,1);}},
        {"extent overflow",[](Code& c){c.place(4,0,0,0x80000000U,UINT32_MAX);}},
    };
    for(const auto& item:bad)suite.test(std::string("unsupported host contract: ")+item.name,[&]{Model m;m.code.image(4);item.add(m.code);m.code.present();m.code.end();Resources resources;failure(run(m,resources));});
    // Fixed source-derived full-frame oracles supplied independently by the
    // reference task; they are never calculated by the scene under test.
    for(const auto& item:dw011_fixture::cases())suite.test(std::string("fixed scene oracle: ")+item.name,[&]{
        Resources resources;resources.files.clear();for(const auto& entry:item.resources)resources.files[entry.key]=read_file(fixtures/entry.filename);
        const auto result=scene::first_frame(read_file(fixtures/item.filename),resources.reader(),item.width,item.height);
        success(result,item.width,item.height,item.rgb32);require(resources.keys==item.reader_keys,"fixed reader sequence");
        require(result.draw_pc==item.draw_pc&&result.draw_value==item.draw_value&&result.callbacks==item.callbacks&&result.layers_drawn==item.layers_drawn&&result.decoded_pixels==item.decoded_pixels,"fixed diagnostics");
    });
    suite.test("PC calculated variables use a session RNG and replayable local clock",[]{
        Model model;model.message=true;
        auto copy=[&](Word to,Word from){
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000000U|to,0x80000000U|from,0xa000003dU});
        };
        copy(107,5);copy(108,6);
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000005U,0x90000136U,0xa000003dU});
        model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000006U,0x900007e9U,0xa000003dU});
        copy(101,0);copy(102,1);copy(103,2);copy(104,3);copy(105,4);copy(106,7);
        model.code.print(1);copy(101,0);model.code.print(2);model.code.end();
        TempGame temp(model);
        const std::string names="rnd\nsystemyear\nsystemmillisecond\nweek\nholiday\ndate\nyear\ndirect3d\n";
        Bytes encrypted(names.begin(),names.end());
        for (auto& byte:encrypted) byte^=0xffU;
        temp.write("spt/var.fxf",encrypted);
        temp.text("spt/varinitdata.xtx","0\n0\n0\n0\n0\n310\n2025\n0\n");
        temp.text("init/game.xtx","useSaijistu 1\n");
        temp.text("nya/saijitsu.xtx","2025 3 10\n");
        auto options=test_options();options.random_seed=1;
        int clock_calls=0;
        options.local_clock=[&]{++clock_calls;return scene::ScriptClockSample{20260308,12345};};
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        scene::GameSession game(temp.root,options);
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"computed script did not reach dialogue");
        require(game.variable(101)==41 && game.variable(102)==2026 && game.variable(103)==345 && clock_calls==1,
            "PC RNG or coalesced local time differed");
        require(game.variable(104)==1 && game.variable(105)==1 && game.variable(106)==2 &&
            game.variable(107)==101 && game.variable(108)==2000,"PC calendar or capability value differed");
        auto saved=game.snapshot();
        scene::GameSession decoration(temp.root,options);
        decoration.step_frame(0);
        scene::InputState advance;advance.advance=true;
        game.step_frame(0,advance);
        require(game.variable(101)==8467,"other session disturbed the RNG sequence");
        game.restore_snapshot(saved);game.step_frame(0,advance);
        require(game.variable(101)==8467,"snapshot lost the RNG state");
        scene::GameSession replay(temp.root,options);
        scene::InputState recorded;recorded.recorded_clock=true;
        recorded.clock_sample=scene::ScriptClockSample{20280301,76543};
        const auto previous_calls=clock_calls;
        replay.step_frame(0,recorded);
        require(replay.variable(102)==2028 && replay.variable(103)==543 && clock_calls==previous_calls,
            "journal replay used the current clock");
        scene::GameSession legacy(temp.root,options);
        scene::InputState old;old.legacy_calculations=true;
        legacy.step_frame(0,old);
        require(legacy.variable(101)==0 && legacy.variable(102)==0 && legacy.variable(107)==310 &&
            legacy.variable(108)==2025 && clock_calls==previous_calls,
            "old journal used new calculated variables");
    });
    suite.test("LPRINT and APPEND scroll rows at fullMessageNumber and roundtrip PC MESSAGE",[]{
        {
            Model def_model;def_model.code.end();
            TempGame def_game(def_model);
            def_game.text("spt/exesetup.xtx","mainScreenWindowSizeX1 640\nmainScreenWindowSizeY1 480\n");
            def_game.text("init/printmessage.xtx","fontSize 24\nLPrintY 100\n");
            scene::GameSession def_session(def_game.root,test_options());
            require(def_session.full_message_number()==11U,
                "default fullMessageNumber did not follow ((screenSizeY - LPrintY) / LNextY) - 1");
        }
        Model model;
        model.extra_messages={
            "Alice\r\nRow1\r\nRow2\r\nRow3",
            "Alice\r\n#-Tail\r\nRow4",
            "Row5\r\nRow6\r\nRow7",
            "Row8",
        };
        model.code.add({6,command,0x22220002U,0U,1,0});
        model.code.add({6,command,0x22220003U,1U,2,0});
        model.code.add({6,command,0x22220003U,2U,3,0});
        model.code.number(0x33330055U,{2}); // SCRIPTMOUSE needs version 16 without voice replay metadata.
        model.code.add({6,command,0x22220003U,3U,4,0});
        model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\n");
        temp.text("init/printmessage.xtx","fullMessageNumber 3\nappendSkipName 1\n");
        temp.text("spt/namecol.xtx","Alice 255 255 255\n");
        scene::GameSession game(temp.root,test_options());
        require(game.full_message_number()==3U,"explicit fullMessageNumber was not applied");
        const auto& first=game.step_frame(0);
        require(first.wait==scene::Wait::Dialogue && first.dialogue.layout_command==0x22220002U &&
            first.dialogue.display_bytes=="Row1\r\nRow2\r\nRow3" && game.append_prefix().empty(),
            "initial overflow LPRINT did not scroll to the last fullMessageNumber rows");
        require(game.backlog().size()==3 &&
            game.backlog().back().text=="Alice\r\nRow1\r\nRow2\r\nRow3",
            "backlog lost scrolled-off top rows from LPRINT");
        const auto pc1=game.export_pc_save();
        const auto parsed1=scene::pc::parse_save(pc1);
        require(parsed1.status.message_count==3 && parsed1.messages[0]=="Row1" &&
            parsed1.messages[1]=="Row2" && parsed1.messages[2]=="Row3",
            "PC save MESSAGE block did not serialize the 3-row scrolled window");
        const auto snap1=game.snapshot();
        nnn::snapshot::Reader snap_reader(snap1);
        std::uint32_t magic=0,version=0;
        snap_reader(magic,version);
        require(version>=9U && version<=16U,"unexpected snapshot version");
        game.restore_pc_save(pc1);
        require(game.state().dialogue.display_bytes=="Row1\r\nRow2\r\nRow3" &&
            game.state().dialogue.layout_command==0x22220002U,
            "restore_pc_save did not preserve scrolled LPRINT window");
        scene::InputState click;click.advance=true;
        const auto& second=game.step_frame(0,click);
        require(second.wait==scene::Wait::Dialogue &&
            second.dialogue.display_bytes=="Row2\r\nRow3Tail\r\nRow4" &&
            game.append_prefix()=="Row2\r\nRow3",
            "APPEND did not skip speaker, connect #-, scroll Row1, and adjust append_prefix");
        const auto pc2=game.export_pc_save();
        const auto parsed2=scene::pc::parse_save(pc2);
        require(parsed2.status.message_count==3 && parsed2.messages[0]=="Row2" &&
            parsed2.messages[1]=="Row3Tail" && parsed2.messages[2]=="Row4",
            "PC save after APPEND scroll did not write updated MESSAGE rows");
        game.restore_pc_save(pc2);
        require(game.state().dialogue.display_bytes=="Row2\r\nRow3Tail\r\nRow4",
            "restore_pc_save failed on scrolled APPEND state");
        const auto& third=game.step_frame(0,click);
        require(third.wait==scene::Wait::Dialogue &&
            third.dialogue.display_bytes=="Row5\r\nRow6\r\nRow7" && game.append_prefix().empty(),
            "APPEND that scrolls off all prior rows kept stale text or prefix");
        game.set_text_length(12,5);
        require(game.visible_text()==0,"full scroll-off APPEND did not reset initial visible_text to 0");
        const auto& fourth=game.step_frame(0,click);
        require(fourth.dialogue.display_bytes=="Row6\r\nRow7\r\nRow8" &&
            game.append_prefix()=="Row6\r\nRow7",
            "subsequent APPEND did not scroll by one row");
        const auto snap16=game.snapshot();
        nnn::snapshot::Reader snap16_reader(snap16);
        std::uint32_t magic16=0,version16=0;
        snap16_reader(magic16,version16);
        require(version16==16U,"SCRIPTMOUSE-only snapshot must retain version 16");
        scene::GameSession from_snap(temp.root,test_options());
        from_snap.restore_snapshot(snap1);
        require(from_snap.step_frame(0,click).dialogue.display_bytes=="Row2\r\nRow3Tail\r\nRow4" &&
            from_snap.backlog().back().text=="Alice\r\nRow1\r\nRow2\r\nRow3Tail\r\nRow4",
            "snapshot roundtrip broke LPRINT APPEND continuation or full backlog");
    });
    suite.test("PC save inspection exposes GAMEVAR and resolves in-game date and weekday",[]{
        require(scene::GameSession::game_weekday(2000,2,29)==2 &&
            scene::GameSession::game_weekday(1900,3,1)==4 &&
            scene::GameSession::game_weekday(2026,11,13)==5 &&
            scene::GameSession::game_weekday(2026,11,14)==6 &&
            scene::GameSession::game_weekday(2026,11,15)==0,
            "game_weekday differed from upstream CCalcuWeek::CalcuWeek");
        const auto check_status_date=[](const Bytes& raw,int month,int day,int weekday) {
            const auto status=scene::pc::parse_save(raw).status;
            require(status.game_month==month && status.game_day==day && status.game_hour==0 &&
                status.game_weekday==weekday,"PC GAMESTATUS date did not match the script calendar");
        };
        for (const bool extended:{false,true}) {
            Model model;model.message=true;
            // Assign var[2] = 2026 (year), var[3] = 1113 (date).
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000002U,0x900007eaU,0xa000003dU});
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000003U,0x90000459U,0xa000003dU});
            model.code.print(1);model.code.end();
            TempGame temp(model);
            const std::string var_names="dummy0\ndummy1\nyear\ndate\n";
            Bytes encrypted(var_names.begin(),var_names.end());
            for (auto& byte:encrypted) byte^=0xffU;
            temp.write(extended ? "spt/var2.fxf" : "spt/var.fxf",encrypted);
            temp.text("init/game.xtx",extended ? "varType 1\n" : "varType 0\n");
            scene::GameSession game(temp.root,test_options());
            const auto vars_meta=scene::GameSession::pc_save_date_variables(temp.root);
            require(vars_meta[0]==2 && vars_meta[1]==3 &&
                game.year_variable_index()==2 && game.date_variable_index()==3,
                "year/date variable index lookup failed");
            require(game.step_frame(0).wait==scene::Wait::Dialogue,"fixture did not reach dialogue");
            const auto raw=game.export_pc_save();
            check_status_date(raw,11,13,5);
            const auto preview=scene::GameSession::inspect_pc_save(raw,0);
            require(preview.vars.size()==(extended ? 2224U : 1024U) &&
                preview.vars[2]==2026 && preview.vars[3]==1113,
                "inspect_pc_save did not return expected GAMEVAR array");
            const auto info=scene::GameSession::inspect_pc_save_game_date(raw,vars_meta[0],vars_meta[1]);
            require(info.valid && info.year==2026 && info.date==1113 &&
                info.month==11 && info.day==13 && info.weekday==5,
                "inspect_pc_save_game_date returned wrong year/month/day/weekday");
            auto leap=scene::pc::parse_save(raw);
            leap.vars[2]=2000;leap.vars[3]=229;
            game.restore_pc_save(scene::pc::write_save(leap));
            check_status_date(game.export_pc_save(),2,29,2);
            leap.vars[3]=301;
            game.restore_pc_save(scene::pc::write_save(leap));
            check_status_date(game.export_pc_save(),3,1,3);
            temp.text("init/game.xtx",std::string(extended ? "varType 1\n" : "varType 0\n")+"notUseYearVar 1\n");
            const auto no_year_meta=scene::GameSession::pc_save_date_variables(temp.root);
            require(no_year_meta[0]==-1 && no_year_meta[1]==3,"notUseYearVar did not suppress year variable");
            scene::GameSession no_year(temp.root,test_options());
            require(no_year.step_frame(0).wait==scene::Wait::Dialogue && no_year.variable(2)==2026,
                "Disabled year binding did not leave the script variable available");
            check_status_date(no_year.export_pc_save(),11,13,1);
            const auto fallback_year=scene::GameSession::inspect_pc_save_game_date(raw,no_year_meta[0],no_year_meta[1]);
            require(fallback_year.valid && fallback_year.year==2000 && fallback_year.month==11 &&
                fallback_year.day==13 && fallback_year.weekday==1,
                "missing year variable did not default to year 2000 (2000/11/13 Monday)");
            const auto year_only=scene::GameSession::inspect_pc_save_game_date(raw,vars_meta[0],-1);
            require(year_only.valid && year_only.year==2026 && year_only.date==0 &&
                year_only.month==0 && year_only.day==0 &&
                year_only.weekday==scene::GameSession::game_weekday(2026,0,0),
                "year-only save date resolution failed when date variable is absent");
            require(!scene::GameSession::inspect_pc_save_game_date(raw,-1,-1).valid &&
                !scene::GameSession::inspect_pc_save_game_date(raw,9999,-1).valid &&
                !scene::GameSession::inspect_pc_save_game_date(raw,-1,9999).valid,
                "invalid or out-of-range year/date variable indices must return !valid");
        }
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame undated(model);
        scene::GameSession game(undated.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"Undated fixture did not reach dialogue");
        check_status_date(game.export_pc_save(),327,67,1); // PC GetVarData(-1) reads 0x7fff.
    });
    suite.test("logical canvas uses old mainControl defaults without depending on render layers",[]{
        Model model;model.code.present();model.code.end();
        TempGame temp(model);
        auto check=[&](int w,int h) {
            auto options=test_options();options.width=options.height=0;
            scene::GameSession game(temp.root,options);
            const auto cfg=game.shared_config_snapshot();
            require(cfg.screen_width==w && cfg.screen_height==h,"logical canvas configuration mismatch");
            require(game.surface().width==static_cast<unsigned>(w) && game.surface().height==static_cast<unsigned>(h),
                "scene buffer differs from the layout canvas");
            auto preview=scene::GameSession::create_ui_preview(temp.root,options);
            require(preview->surface().width==static_cast<unsigned>(w) && preview->surface().height==static_cast<unsigned>(h),
                "menu background buffer differs from the scene canvas");
        };
        check(800,600);
        temp.text("init/mainControl.xtx","windowSizeX 960\nwindowSizeY 540\nrealWindowSizeX1 1920\nrealWindowSizeY1 1080\n");
        check(960,540);
        const std::string encrypted="windowSizeX 1024\nwindowSizeY 768\n";
        Bytes bytes(encrypted.begin(),encrypted.end());
        for (auto& byte:bytes) byte^=0xffU;
        temp.write("init2/mainControl.fxf",bytes);
        check(1024,768);
        temp.text("spt/exesetup.xtx","mainScreenWindowSizeX1 1280\nmainScreenWindowSizeY1 720\n");
        check(1280,720);
    });
    suite.test("shared_config_snapshot locks cross-layer fields and WINDOWPERCENT transparency contract",[]{
        Model model;model.message=true;
        model.code.number(effect,{0,54,0,0,0,0});
        model.code.number(0x3333001cU,{1,0,2}); // STARTKOMA window visible
        model.code.present(1);
        model.code.number(0x33330011U,{});      // PREPAREOVERLAP
        model.code.number(0x22220005U,{0,2});   // OVERLAP
        model.code.end();
        TempGame temp(model);temp.write("fixture.exe",executable_save_fixture(32,32));
        temp.text("spt/exesetup.xtx","mainScreenWindowSizeX1 1024\nmainScreenWindowSizeY1 768\n");
        temp.text("init/game.xtx","frameTime 16\ncodeByte 2\ntaikenFlag 1\nlayerExpand 32\nvarType 1\n");
        temp.text("init/printmessage.xtx",
            "windowMessageNumber 3\nfullMessageNumber 14\nfontSize 26\n"
            "printX 40\nprintY 520\nnextX 2\nnextY 34\n"
            "LPrintX 60\nLPrintY 80\nLNextX 4\nLNextY 36\nappendSkipName 0\n");
        temp.text("init/title.xtx","bgmNumber 5\n");
        temp.text("init/messageWindow.xtx","filenameWindow1 ta_meswin\nprintX 0\nprintY 0\nsizeX 1\nsizeY 1\n");
        const std::string var_names="v0\nyear\ndate\n";
        Bytes encrypted(var_names.begin(),var_names.end());
        for (auto& byte:encrypted) byte^=0xffU;
        temp.write("spt/var2.fxf",encrypted);
        const auto meswin=asset("tiny_green");
        temp.write("dwq/sys/ta_meswin.dwq",meswin);
        auto options=initialization_options();
        options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
        scene::GameSession game(temp.root,options);
        const auto snap0=game.shared_config_snapshot();
        const auto arr0=snap0.to_array();
        require(arr0.size()==scene::GameSession::SharedConfigSnapshot::size && arr0.size()==28U,
            "unexpected shared_config_snapshot size");
        require(arr0[0]==1024 && arr0[1]==768 && arr0[2]==16 && arr0[3]==2 &&
            arr0[4]==1 && arr0[5]==2 && arr0[6]==32 && arr0[7]==32 &&
            arr0[8]==32 && arr0[9]==1 && arr0[10]==3 && arr0[11]==14 &&
            arr0[12]==26 && arr0[13]==40 && arr0[14]==520 && arr0[15]==2 &&
            arr0[16]==34 && arr0[17]==60 && arr0[18]==80 && arr0[19]==4 &&
            arr0[20]==36 && arr0[21]==0 && arr0[22]==0 && arr0[23]==100 &&
            arr0[25]==5 && arr0[26]==1 && arr0[27]==2,
            "shared_config_snapshot array contract mismatch");
        require(game.window_opacity_percent()==100,"default WINDOWPERCENT=0 must yield 100% window opacity");
        require(game.set_system_parameter(nnn::NNNPARAM_WINDOWPERCENT,35),"failed to set NNNPARAM_WINDOWPERCENT=35");
        const auto arr35=game.shared_config_snapshot().to_array();
        require(arr35[22]==35 && arr35[23]==65 && game.window_opacity_percent()==65,
            "WINDOWPERCENT=35 must represent 35% transparency / 65% opacity");
        require(game.set_system_parameter(nnn::NNNPARAM_WINDOWPERCENT,100),"failed to set NNNPARAM_WINDOWPERCENT=100");
        const auto arr100=game.shared_config_snapshot().to_array();
        require(arr100[22]==100 && arr100[23]==0 && game.window_opacity_percent()==0,
            "WINDOWPERCENT=100 must represent 100% transparency / 0% opacity");
        require(game.step_frame(0).wait==scene::Wait::Draw,"did not reach initial DRAW");
        scene::InputState click;click.advance=true;
        require(game.step_frame(0,click).wait==scene::Wait::Overlap,"did not reach OVERLAP");
        require(game.step_frame(2*game.frame_ms()).wait==scene::Wait::Running,"did not reach OVERLAP endpoint");
        require(game.surface().rgb==Bytes{0,0,0},"WINDOWPERCENT=100 painted a non-transparent message window");
        Model model2=model;
        TempGame temp2(model2);temp2.write("fixture.exe",executable_save_fixture(32,32));
        temp2.text("init/game.xtx","noMessageWindowFlag 0\n");
        temp2.text("init/messageWindow.xtx","filenameWindow1 ta_meswin\nprintX 0\nprintY 0\nsizeX 1\nsizeY 1\n");
        temp2.write("dwq/sys/ta_meswin.dwq",meswin);
        auto options2=initialization_options();
        options2.runtime=std::make_shared<nnn::RuntimeContext>(temp2.root);
        scene::GameSession opaque_game(temp2.root,options2);
        opaque_game.set_system_parameter(nnn::NNNPARAM_WINDOWPERCENT,0);
        require(opaque_game.step_frame(0).wait==scene::Wait::Draw,"opaque game did not reach DRAW");
        require(opaque_game.step_frame(0,click).wait==scene::Wait::Overlap,"opaque game did not reach OVERLAP");
        require(opaque_game.step_frame(2*opaque_game.frame_ms()).wait==scene::Wait::Running,"opaque game did not reach OVERLAP endpoint");
        require(opaque_game.surface().rgb!=Bytes{0,0,0},"WINDOWPERCENT=0 did not paint an opaque message window");
    });
    suite.test("EXE header size follows a delayed stack-local argument and rejects clobbers or branches",[]{
        TempGame temp(Model{});
        auto exe=executable_save_fixture(16,16);
        exe.resize(0xe00);le32(exe,0x178+80+16,0x800);
        std::copy_n("GAMESTATUS",11,exe.begin()+0x430);
        constexpr std::size_t function=0xa00;
        Bytes writer{0x55,0x8b,0xec,0x83,0xec,0x18,0x89,0x4d,0xe8,
            0xc7,0x45,0xec,0xb0,0x1b,0,0};
        writer.resize(203,0x90);
        writer.insert(writer.end(),{0x68,0x30,0x20,0x40,0,0x6a,2,0x8b,0x45,0xec,0x50,
            0x8b,0x4d,0xe8,0x83,0xc1,0x68,0x51,0x8b,0x4d,0xe8,0xe8,0,0,0,0});
        le32(writer,225,static_cast<Word>(0x800-(function+229)));
        const auto write=[&]{std::copy(writer.begin(),writer.end(),exe.begin()+function);temp.write("game.exe",exe);};
        write();
        require(scene::pc::executable_save_layout(temp.root).status_bytes==7088,
            "delayed stack-local GAMESTATUS size was missed");
        le32(writer,12,8112);write();
        require(scene::pc::executable_save_layout(temp.root).status_bytes==8112,
            "parser assumed a fixed GAMESTATUS size instead of following the local");
        writer[190]=0x89;writer[191]=0x45;writer[192]=0xec;write();
        require(!scene::pc::executable_save_layout(temp.root).status_bytes,
            "overwritten stack local was treated as a constant");
        writer[190]=0x89;writer[191]=0x85;le32(writer,192,0xffffffec);write();
        require(!scene::pc::executable_save_layout(temp.root).status_bytes,
            "wide-displacement overwrite was ignored");
        std::fill(writer.begin()+190,writer.begin()+196,0x90);
        writer[190]=0x8b;writer[191]=0xe8;write();
        require(!scene::pc::executable_save_layout(temp.root).status_bytes,
            "modified frame pointer was treated as the original stack frame");
        writer[190]=0x75;writer[191]=2;writer[192]=0x90;write();
        require(!scene::pc::executable_save_layout(temp.root).status_bytes,
            "branch-dependent stack local was treated as a single constant");
    });
    suite.test("EXT uses writer operands, persists none or failure distinctly, and never guesses from status size",[]{
        Model model;model.message=true;model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","saveLog 0\n");
        auto exe=executable_save_fixture(32,32,65568,5024);
        extension_writer(exe,37);
        temp.write("game.exe",exe);
        auto options=initialization_options();
        scene::GameSession first(temp.root,options);
        require(first.step_frame(0).wait==scene::Wait::Dialogue,"explicit EXT writer did not launch");
        const auto original=first.export_pc_save();
        auto saved=scene::pc::parse_save(original);
        require(saved.status_bytes==5024 && saved.extension_code_base==37 && saved.extensions.size()==1,
            "5024-byte status overrode the actual EXT starting code");
        extension_writer(exe,113);temp.write("game.exe",exe);
        options.analyze_executable=false;
        scene::GameSession cached(temp.root,options);
        cached.restore_pc_save(original);
        require(scene::pc::parse_save(cached.export_pc_save()).extension_code_base==37,
            "a changed EXE or disabled parser replaced the existing configuration");
        const auto regenerated=scene::GameSession::pc_save_configuration(temp.root,true);
        require(regenerated && regenerated->extension_start_code==113,"manual regeneration ignored the actual operand");
        scene::GameSession updated(temp.root,options);updated.restore_pc_save(original);
        require(scene::pc::parse_save(updated.export_pc_save()).extension_code_base==113,
            "an imported save overrode the configured EXT writer");

        auto conflict=exe;extension_writer(conflict,37);temp.write("translated.exe",conflict);
        const auto failed=scene::GameSession::pc_save_configuration(temp.root,true);
        require(failed && failed->extension_start_code==-1,"conflicting EXT writers were labeled none or picked arbitrarily");
        manually_resolve_fixture_ext(temp,options,37);
        // A malformed writer with the same EXT format string is not evidence.
        std::filesystem::remove(temp.root/"translated.exe");
        exe[0x800]=0x90;temp.write("game.exe",exe);
        require(!scene::pc::executable_save_layout(temp.root).extension_code_base,"unvalidated MakeHeader callee was accepted");
        require(scene::GameSession::pc_save_configuration(temp.root,true)->extension_start_code==-1,
            "missing write evidence was relabeled as no EXT");

        // The same unrecognized writer is harmless when no extensions exist.
        temp.write("spt/var.fxf",{0x8e,0xf5});
        temp.text("init/game.xtx","layerExpand 16\nsaveLog 0\n");
        const auto none=scene::GameSession::pc_save_configuration(temp.root,true);
        require(none && none->extension_start_code==0,"zero extension count did not produce none");
        const auto text=read_file(none->file);
        require(std::string(text.begin(),text.end()).find(u8"ext_start_code 无")!=std::string::npos,
            "confirmed absence was not written as none");
        scene::GameSession no_ext(temp.root,options);
        require(no_ext.step_frame(0).wait==scene::Wait::Dialogue && scene::pc::parse_save(no_ext.export_pc_save()).extensions.empty(),
            "a game without EXT was unnecessarily blocked");
    });
    suite.test("EXT lengths follow the validated writer and survive cached reads without saves",[]{
        TempGame temp(Model{});
        temp.write("spt/var.fxf",{0x8e,0xf5});
        temp.text("init/game.xtx","extSaveDataNumber 3\nextSaveDataSize1 123\nextSaveDataSize2 0\n");
        auto image=executable_save_fixture(16,16);
        extension_size_writer(image);
        temp.write("game.exe",image);
        const auto cfg=scene::GameSession::pc_save_configuration(temp.root,true);
        require(cfg && cfg->extension_enabled==1 && cfg->extension_start_code==100 &&
            cfg->extension_sizes==std::vector<int>({17,0,52}),"writer-linked EXE lengths were not resolved in index order");
        const auto original=read_file(cfg->file);
        std::string layout(original.begin(),original.end());
        require(layout.find("ext_block_size 17 exe")!=std::string::npos,"EXE provenance was not recorded");

        // A corrupt jump-table pointer invalidates lengths but leaves the proven start code.
        le32(image,0x844,0xffffffffU);
        temp.write("game.exe",image);
        const auto cached=scene::GameSession::pc_save_configuration(temp.root,false);
        require(cached && cached->extension_sizes==cfg->extension_sizes,"cached inspection reparsed the EXE");
        const auto fallback=scene::GameSession::pc_save_configuration(temp.root,true);
        require(fallback && fallback->extension_start_code==100 &&
            fallback->extension_sizes==std::vector<int>({123,0,-1}),"invalid EXE lengths hid config values or fabricated sizes");
        const auto bytes=read_file(fallback->file);
        const std::string persisted(bytes.begin(),bytes.end());
        require(persisted.find("ext_block_size 123 game_files")!=std::string::npos &&
            persisted.find("ext_block_size -1 unknown")!=std::string::npos,"fallback size provenance was lost");

        layout.erase(layout.find("ext_block_count"));
        layout.replace(0,std::string("emberfall_system 4").size(),"emberfall_system 3");
        temp.text("init/emberfall-system.cfg",layout);
        const auto old=scene::GameSession::pc_save_configuration(temp.root,false);
        require(old && old->extension_enabled==1 && old->extension_start_code==100 && old->extension_sizes.empty(),
            "V3 configuration lost its authoritative EXT code");
    });
    suite.test("PC legacy 5024-byte GAMESTATUS, code-9 EXT1, scheduled EXE layout, and game-extension rejection",[]{
        Model model;model.message=true;model.message_text="LegacyRow1\r\nLegacyRow2";
        model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","codeByte 1\nuseDefaultOkikae 1\nlayerExpand 16\nsaveLog 0\n");
        temp.text("nya/okikae.xtx","0,Hero\n");
        temp.write("spt/var.fxf",{0x8e,0xf5});
        // Build a synthetic PE whose GAMESTATUS MakeHeader call uses MSVC-scheduled instructions:
        // PUSH "GAMESTATUS"; AND edx,0xffff; PUSH 2; MOV [esi+0x94],ecx; INC eax; PUSH 5024; PUSH ebx; MOV ecx,esi; CALL rel32
        auto exe=executable_save_fixture(16,16,8224,0);
        const std::string_view status_name("GAMESTATUS\0",11);
        std::copy(status_name.begin(),status_name.end(),exe.begin()+0x400+48);
        const Word status_va=0x402000U+48U;
        Bytes scheduled{
            0x68,0,0,0,0,
            0x81,0xe2,0xff,0xff,0x00,0x00,
            0x6a,0x02,
            0x89,0x8e,0x94,0x00,0x00,0x00,
            0x40,
            0x68,0xa0,0x13,0x00,0x00,
            0x53,
            0x8b,0xce,
            0xe8,0x10,0x00,0x00,0x00
        };
        le32(scheduled,1,status_va);
        std::copy(scheduled.begin(),scheduled.end(),exe.begin()+0x200+256);
        system_save_names(exe,1);
        std::vector<std::string> okikae_names(scene::pc::okikae_count);
        okikae_names[0]="Hero";
        // Register okikae in CAutoSaveDataList ("dummy", "face", "okikae", "").
        std::copy_n("dummy",5,reinterpret_cast<char*>(exe.data()+0x560));
        std::copy_n("face",4,reinterpret_cast<char*>(exe.data()+0x580));
        std::copy_n("okikae",6,reinterpret_cast<char*>(exe.data()+0x5a0));
        extension_writer(exe,9);
        temp.write("legacy.exe",exe);

        const auto detected=scene::pc::executable_save_layout(temp.root);
        require(detected.extension_code_base==9U,"fixture EXT writer was not recognized");
        require(detected.layer_records==16U && detected.message_width==128U &&
            detected.status_bytes==scene::pc::legacy_status_bytes &&
            detected.registers_okikae==true,
            "scheduled MakeHeader PE did not detect 5024-byte GAMESTATUS layout");
        const auto cfg=scene::GameSession::pc_save_configuration(temp.root,true);
        require(cfg && cfg->status_bytes==scene::pc::legacy_status_bytes && cfg->executable_status_bytes,
            "save_layout cache rejected 5024-byte status_bytes");
        const auto cached_cfg=scene::GameSession::pc_save_configuration(temp.root,false);
        require(cached_cfg && cached_cfg->status_bytes==scene::pc::legacy_status_bytes,
            "emberfall-system.cfg did not round-trip 5024-byte status_bytes");

        scene::GameSession game(temp.root,initialization_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"legacy fixture did not reach dialogue");
        const auto exported=game.export_pc_save();
        const auto parsed=scene::pc::parse_save(exported);
        require(parsed.status_bytes==scene::pc::legacy_status_bytes &&
            parsed.extension_code_base==scene::pc::legacy_extension_code &&
            parsed.extensions.size()==1 &&
            scene::pc::read_okikae(parsed.extensions[0]).at(0)=="Hero",
            "legacy 5024-byte GameSession export did not write code=9 EXT1 okikae");
        const auto preview=scene::GameSession::inspect_pc_save(exported,64*1024);
        require(preview.summary=="LegacyRow1 LegacyRow2" && preview.vars.size()==1024U && preview.width>0 &&
            parsed.status.large_comments[0].empty() && parsed.status.mini_comment.empty(),
            "inspect_pc_save failed on 5024-byte GAMESTATUS + code=9 EXT1 save");
        scene::GameSession restored(temp.root,initialization_options());
        restored.restore_pc_save(exported);
        require(restored.state().dialogue.display_bytes==model.message_text,
            "restore_pc_save failed on 5024-byte GAMESTATUS + code=9 EXT1 save");

        auto code8=parsed;
        code8.omake.reset();
        code8.extension_code_base=scene::pc::min_legacy_extension_code;
        const auto code8_bytes=scene::pc::write_save(code8);
        const auto code8_parsed=scene::pc::parse_save(code8_bytes);
        require(code8_parsed.extension_code_base==scene::pc::min_legacy_extension_code &&
            code8_parsed.extensions==code8.extensions,
            "code=8 EXT1 round-trip failed");

        // Verify game-defined PC extensions (extSaveDataNumber > 0) are still strictly rejected.
        TempGame ext_game_dir(model);ext_game_dir.write("fixture.exe",executable_save_fixture(16,16));
        ext_game_dir.text("init/game.xtx","layerExpand 16\nsaveLog 0\nextSaveDataNumber 1\n");
        ext_game_dir.write("spt/var.fxf",{0x8e,0xf5});
        scene::GameSession ext_game(ext_game_dir.root,initialization_options());
        require(ext_game.step_frame(0).wait==scene::Wait::Dialogue,"extSaveDataNumber fixture did not reach dialogue");
        bool export_rejected=false,load_rejected=false;
        try { (void)ext_game.export_pc_save(); }
        catch (const std::runtime_error& e) {
            export_rejected=std::string_view(e.what()).find("Unsupported game-defined PC extension")!=std::string_view::npos;
        }
        auto fake_ext_save=parsed;
        fake_ext_save.extensions={Bytes(64,0)};
        const auto fake_ext_bytes=scene::pc::write_save(fake_ext_save);
        try { ext_game.restore_pc_save(fake_ext_bytes); }
        catch (const std::runtime_error& e) {
            load_rejected=std::string_view(e.what()).find("Unsupported game-defined PC extension")!=std::string_view::npos;
        }
        require(export_rejected && load_rejected,
            "PcExtension::Game must continue to throw Unsupported game-defined PC extension");

        const std::filesystem::path local_mushiai="/mnt/c/Users/a7188/Desktop/\xe8\x99\xab\xe7\x88\xb1\xe5\xb0\x91\xe5\xa5\xb3 Ver1.10";
        const auto local_sav=local_mushiai/"sav/data0.sav";
        std::error_code ec;
        if (std::filesystem::is_regular_file(local_sav,ec)) {
            const auto raw_sav=read_file(local_sav);
            const auto real_parsed=scene::pc::parse_save(raw_sav);
            require(real_parsed.status_bytes==scene::pc::legacy_status_bytes &&
                real_parsed.extension_code_base==scene::pc::legacy_extension_code &&
                real_parsed.extensions.size()==1,
                "real mushiai data0.sav did not parse as 5024-byte GAMESTATUS + code=9 EXT1");
            const auto rewritten=scene::pc::parse_save(scene::pc::write_save(real_parsed));
            require(rewritten.status_bytes==scene::pc::legacy_status_bytes &&
                rewritten.extension_code_base==scene::pc::legacy_extension_code &&
                rewritten.extensions==real_parsed.extensions,
                "real mushiai data0.sav lost extension_code_base or payload on write_save round-trip");
            const auto slot_preview=scene::GameSession::inspect_pc_save(raw_sav,256*1024);
            require(slot_preview.time[0]>=2000 && slot_preview.vars.size()==1024U,
                "inspect_pc_save failed on real mushiai data0.sav");
            const auto real_exe_layout=scene::pc::executable_save_layout(local_mushiai);
            require(real_exe_layout.status_bytes==scene::pc::legacy_status_bytes &&
                real_exe_layout.layer_records==16U && real_exe_layout.message_width==128U,
                "executable_save_layout failed to detect 5024-byte GAMESTATUS on real mushiai EXE");
        }
    });
    suite.test("PC GAMEVAR exports live system variables via GetVarForSave while SetVarByLoad preserves runtime system variables",[]{
        for (const bool extended:{false,true}) {
            Model model;model.message=true;
            // Assign story var[5] = 42, system var[205] = 777, upper story var[305 or 1205] = 888.
            const Word upper_var=extended ? 1205U : 305U;
            const Word high_sys_var=extended ? 1199U : 299U;
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000005U,0x9000002aU,0xa000003dU});
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x800000cdU,0x90000309U,0xa000003dU});
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000000U|high_sys_var,0x900001bcU,0xa000003dU});
            model.code.add({8,0x66660005U,0,0xa0000000U,3,0x80000000U|upper_var,0x90000378U,0xa000003dU});
            model.code.print(1);model.code.end();
            TempGame temp(model);
            const std::string var_names="v0\nv1\n";
            Bytes encrypted(var_names.begin(),var_names.end());
            for (auto& byte:encrypted) byte^=0xffU;
            temp.write(extended ? "spt/var2.fxf" : "spt/var.fxf",encrypted);
            temp.text("init/game.xtx",extended ? "varType 1\n" : "varType 0\n");
            auto options=test_options();
            options.runtime=std::make_shared<nnn::RuntimeContext>(temp.root);
            scene::GameSession game(temp.root,options);
            require(game.step_frame(0).wait==scene::Wait::Dialogue,"GAMEVAR fixture did not reach dialogue");
            const auto raw=game.export_pc_save();
            const auto saved=scene::pc::parse_save(raw);
            const auto preview=scene::GameSession::inspect_pc_save(raw,0);
            require(saved.vars.size()==(extended ? 2224U : 1024U) &&
                saved.vars[5]==42 && saved.vars[205]==777 && saved.vars[high_sys_var]==444 &&
                saved.vars[upper_var]==888 &&
                preview.vars[205]==777 && preview.vars[high_sys_var]==444,
                "export_pc_save did not export live system variables in GAMEVAR");
            // Mutate system variable 205 in shared_runtime after saving; SetVarByLoad must keep 999!
            options.runtime->set_system_variable(5,999);
            scene::GameSession loaded(temp.root,options);
            loaded.restore_pc_save(raw);
            require(loaded.variable(5)==42 && loaded.variable(upper_var)==888 &&
                loaded.variable(205)==999 && loaded.variable(high_sys_var)==444,
                "restore_pc_save overwrote live shared_runtime system variables or missed story variables");
        }
    });
    suite.test("AdjustLoadBGM remaps loaded BGM unconditionally or gated by adjustLoadBGMVarName",[]{
        Model model;model.message=true;
        model.code.number(nnn::audio::music,{1,0,0,0,0});
        model.code.print(1);model.code.end();
        TempGame temp(model);
        temp.text("spt/bgmlist.xtx","first,First\nsecond,Second\nthird,Third\n");
        const auto tone1=read_file(fixtures/"assets/tone_first.wgq");
        const auto tone2=read_file(fixtures/"assets/tone_second.wgq");
        temp.write("wgq/first.wgq",tone1);
        temp.write("wgq/second.wgq",tone2);
        temp.write("wgq/third.wgq",tone2);
        const std::string var_names="v0\nv1\nv2\nv3\nclear_story\n";
        Bytes encrypted(var_names.begin(),var_names.end());
        for (auto& byte:encrypted) byte^=0xffU;
        temp.write("spt/var.fxf",encrypted);
        temp.text("init/game.xtx","varType 0\nadjustLoadBGMFlag 1\nadjustLoadBGMNumber1 2\n");

        auto options=test_options();
        options.audio.default_music_fade_out=0;
        scene::GameSession base_game(temp.root,options);
        require(base_game.step_frame(0).wait==scene::Wait::Dialogue &&
            base_game.audio().pc_state().music_number==0,
            "AdjustLoadBGM fixture did not play track 1");
        const auto save_track0=base_game.export_pc_save();

        // 1) Unconditional remap when adjustLoadBGMVarName is omitted: 0 -> 1 ("second").
        scene::GameSession uncond(temp.root,options);
        uncond.restore_pc_save(save_track0);
        require(uncond.audio().pc_state().music_number==1 &&
            uncond.audio().state().bgm.name=="second",
            "unconditional AdjustLoadBGM did not remap track 0 -> 1");

        // Unmapped track (2 -> "third") and stopped BGM (-1) stay unchanged.
        auto parsed_unmapped=scene::pc::parse_save(save_track0);
        parsed_unmapped.status.bgm_number=2;
        uncond.restore_pc_save(scene::pc::write_save(parsed_unmapped));
        require(uncond.audio().pc_state().music_number==2 &&
            uncond.audio().state().bgm.name=="third",
            "AdjustLoadBGM altered an unmapped BGM track");
        parsed_unmapped.status.bgm_number=-1;
        uncond.restore_pc_save(scene::pc::write_save(parsed_unmapped));
        require(uncond.audio().pc_state().music_number==-1,
            "AdjustLoadBGM started music when saved bgm_number was -1");

        // 2) Conditional remap gated by adjustLoadBGMVarName (evaluated AFTER SetVarByLoad).
        temp.text("init/game.xtx",
            "varType 0\nadjustLoadBGMFlag 1\nadjustLoadBGMVarName clear_story\nadjustLoadBGMNumber1 2\n");
        auto gate_off=scene::pc::parse_save(save_track0);
        gate_off.vars[4]=0;
        scene::GameSession gated(temp.root,options);
        gated.restore_pc_save(scene::pc::write_save(gate_off));
        require(gated.audio().pc_state().music_number==0 &&
            gated.audio().state().bgm.name=="first",
            "AdjustLoadBGM remapped when adjustLoadBGMVarName was 0");
        auto gate_on=gate_off;
        gate_on.vars[4]=1;
        gated.restore_pc_save(scene::pc::write_save(gate_on));
        require(gated.audio().pc_state().music_number==1 &&
            gated.audio().state().bgm.name=="second",
            "AdjustLoadBGM did not remap after SetVarByLoad restored non-zero gate variable");
    });
    suite.test("First movie exit color remains available until the next real presentation",[]{
        for (const bool filled:{false,true}) {
        for (bool intermediate_yield:{false,true}) {
        Model model;
        model.code.number(effect,{0,54,0,200,0,0});
        model.code.user(0,{1});
        if (intermediate_yield) model.code.present(1);
        model.code.number(0x33330011U,{});
        model.code.number(effect,{0,54,0,0,0,200});
        model.code.number(0x22220005U,{0,2});
        model.code.end();
        TempGame temp(model);
        temp.text("spt/command.xtx","printmovie,0\n");
        temp.text("init/game.xtx","printmovieIsDefault 1\n");
        temp.text("spt/movielist.xtx","intro,Intro\n");
        temp.text("init/printmovie.xtx","fillExitScreenFlag "+std::to_string(filled?1:0)+
            "\nexitFadeOutColorR 12\nexitFadeOutColorG 34\nexitFadeOutColorB 56\nlastWait 0\n");
        scene::GameSession game(temp.root,test_options());
        scene::InputState interactive;interactive.play_movies=true;
        require(game.step_frame(0,interactive).wait==scene::Wait::Movie,"PRINTMOVIE did not yield to the host");
        scene::InputState finished;finished.advance=true;
        const auto resumed=game.step_frame(0,finished).wait;
        if (intermediate_yield) {
            require(resumed==scene::Wait::Draw,"movie did not resume into DRAW");
            (void)game.surface(); // Inspection is not an acknowledgement of presentation.
            require(game.step_frame(20,finished).wait==scene::Wait::Overlap,"DRAW did not resume into the wipe");
        } else require(resumed==scene::Wait::Overlap,"movie did not resume into the wipe");
        require(game.surface().rgb==(filled?Bytes({12,34,56}):Bytes({0,0,0})),
            "movie exit retained the old scene or erased the configured exit frame before capture");
        }
        }
    });
    suite.test("A short retained DRAW waits for its own displayed plane before the next capture",[]{
        for (const bool long_message:{false,true}) for (const Word draw_frames:{1U,2U}) {
        Model model;model.message=true;
        model.code.number(effect,{0,54,0,90,0,0});
        if (long_message) {
            model.code.add({6,command,0x22220002U,0,1,0});
            model.code.number(0x3333001bU,{2,2}); // STARTMESSAGE nextWindow=2 retains the original window.
        } else model.code.print(1);
        model.code.present(draw_frames);
        model.code.number(0x33330011U,{});
        model.code.number(effect,{0,54,0,0,0,90});
        model.code.number(0x22220005U,{0,2});
        model.code.end();
        TempGame temp(model);temp.text("init/printmessage.xtx","drawWindowWithMessageFlag 1\n");
        scene::GameSession game(temp.root,test_options());
        scene::StoryCompositor compositor;
        auto mailbox=compositor.mailbox();mailbox->set_attached(true);
        using Outcome=scene::StoryCompositor::PresentOutcome;
        const auto submit=[](const auto&){return true;};
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"first PRINT not reached");
        const Bytes first{0,100,0,255};
        mailbox->push(first.data(),4,1,1,game.expected_plane_key());
        require(compositor.present(game,true,true,submit)==Outcome::Presented,"first PRINT not presented");
        scene::InputState click;click.advance=true;
        require(game.step_frame(0,click).wait==scene::Wait::Draw && game.state().remaining_frames==draw_frames,
            "short DRAW not reached");
        require(compositor.present(game,false,true,submit)==Outcome::SkippedPending && compositor.waiting_for_draw(game),
            "old Dialogue plane must not authorize the retained DRAW timer");
        const Bytes current{0,0,200,255};
        mailbox->push(current.data(),4,1,1,game.expected_plane_key());
        require(compositor.present(game,false,true,[](const auto&){return false;})==Outcome::SubmitFailed &&
            compositor.waiting_for_draw(game),"failed surface submission acknowledged the short DRAW");
        require(compositor.present(game,false,true,submit)==Outcome::Presented && !compositor.waiting_for_draw(game),
            "ready DRAW did not release the presentation wait");
        if (draw_frames==2)
            require(game.step_frame(game.frame_ms()).wait==scene::Wait::Draw,"two-frame DRAW consumed its final tick early");
        require(game.step_frame(game.frame_ms()).wait==scene::Wait::Overlap && game.surface().rgb==Bytes({0,0,200}),
            "PREPAREOVERRAP lost the displayed short DRAW");
        }
    });
    suite.test("PlaneMailbox replaces, removes and resizes the floating plane",[]{
        scene::PlaneMailbox mailbox;
        mailbox.set_attached(true);
        const scene::PlaneKey key{};
        const std::array<Byte,16> rgba{};
        const std::array<Byte,8> first{20,30,40,255, 50,60,70,255};
        const std::array<Byte,8> second{80,90,100,255, 110,120,130,255};
        mailbox.push(rgba.data(),8,2,1,key,true,first.data(),8);
        mailbox.push(rgba.data(),8,2,1,key,true,second.data(),8);
        mailbox.push(rgba.data(),8,2,1,key,true,first.data(),8);
        require(mailbox.snapshot().plane->floating_rgba==Bytes(first.begin(),first.end()),
            "replacement kept old floating pixels");
        mailbox.push(rgba.data(),8,2,1,key,true);
        require(mailbox.snapshot().plane->floating_rgba.empty(),"removed floating plane kept pixels");

        const std::array<Byte,16> padded{1,2,3,255, 99,99,99,99, 4,5,6,255, 88,88,88,88};
        mailbox.push(rgba.data(),4,1,2,key,true,padded.data(),8);
        require(mailbox.snapshot().plane->floating_rgba==Bytes({1,2,3,255,4,5,6,255}),
            "restored floating plane included stride padding");
        mailbox.push(rgba.data(),8,2,2,key,true,rgba.data(),8);
        const auto resized=mailbox.snapshot().plane;
        require(resized->width==2 && resized->height==2 && resized->floating_rgba==Bytes(rgba.begin(),rgba.end()),
            "resized floating plane kept stale pixels or dimensions");
    });
    suite.test("StoryCompositor retains complete frames for late UI, wakes on revisions, and captures clean wipes",[]{
        constexpr Word prepare_overlap_fn=0x33330011U,overlap_cmd=0x22220005U;
        Model model;
        model.extra_messages={"First line","Second line"};
        model.code.image(0,1);
        model.code.number(effect,{0,0});
        model.code.print(1,0);
        model.code.print(2,1);
        model.code.number(prepare_overlap_fn,{});
        model.code.image(0,2);
        model.code.number(effect,{0,0});
        model.code.number(overlap_cmd,{0,2});
        model.code.end();

        TempGame temp(model);
        temp.write("dwq/red.dwq",asset("tiny_red"));
        temp.write("dwq/green.dwq",asset("tiny_green"));
        auto options=test_options();
        options.width=1;options.height=1;
        auto game=std::make_unique<scene::GameSession>(temp.root,options);

        std::vector<std::string> warnings;
        auto compositor=std::make_unique<scene::StoryCompositor>(
            std::make_shared<scene::PlaneMailbox>(),
            [&](const std::string& msg){ warnings.push_back(msg); });
        auto ui_token=compositor->mailbox();
        ui_token->set_attached(true);

        emberfall::render::Surface submitted;
        unsigned submit_count=0;
        const auto submit=[&](const emberfall::render::Surface& s){
            submitted=s;
            ++submit_count;
            return true;
        };

        // Step to Line 1 ("First line").
        require(game->step_frame(0).wait==scene::Wait::Dialogue,"did not reach first dialogue line");
        const auto key1=game->expected_plane_key();
        require(key1[0]==static_cast<std::int32_t>(scene::Wait::Dialogue) && key1[1]==1 && key1[2]==1,
            "unexpected expected_plane_key on line 1");

        using Outcome=scene::StoryCompositor::PresentOutcome;
        // R1: Ticks 1 and 2 skip without blocking or logging while waiting for matching UI plane.
        require(compositor->present(*game,true,true,submit)==Outcome::SkippedPending &&
            compositor->skipped_ticks()==1 && submit_count==0 && warnings.empty(),
            "tick 1 should skip pending UI plane");
        require(compositor->present(*game,false,true,submit)==Outcome::SkippedPending &&
            compositor->skipped_ticks()==2 && submit_count==0 && warnings.empty(),
            "tick 2 should skip pending UI plane");
        // The warning threshold never authorizes a bare scene or a false ack.
        for (unsigned tick=0;tick<60;++tick)
            require(compositor->present(*game,false,true,submit)==Outcome::SkippedPending &&
                submit_count==0 && warnings.size()==1 && compositor->presented_plane_key()==scene::PlaneKey{},
                "late UI exposed an incomplete frame or generated repeated warnings");

        // UI pushes Line 1 plane (0,180,0,255): immediate 0-skip wakeup!
        const std::array<Byte,4> green_ui{0,180,0,255};
        ui_token->push(green_ui.data(),4,1,1,key1,true);
        require(compositor->present(*game,false,true,submit)==Outcome::Presented &&
            compositor->skipped_ticks()==0 && submit_count==1 &&
            submitted.rgb==Bytes({0,180,0}) &&
            compositor->presented_plane_key()==key1,
            "matching UI plane did not wake up with 0 skips");

        // Same-key update (typewriter / ui_state key[5]) skips 0 frames and updates presented_plane_key()[5].
        auto key1_substate=key1;
        key1_substate[5]=(1<<16)|3;
        const std::array<Byte,4> teal_ui{0,220,40,255};
        ui_token->push(teal_ui.data(),4,1,1,key1_substate,true);
        require(!game->needs_redraw(),"static scene should not need C++ layer redraw");
        require(compositor->present(*game,false,true,submit)==Outcome::Presented &&
            compositor->skipped_ticks()==0 && submit_count==2 &&
            submitted.rgb==Bytes({0,220,40}) &&
            compositor->presented_plane_key()[5]==((1<<16)|3),
            "same-key revision/ui_state update did not present with 0 skips");

        // .sav MINICG captures composed frame (0,220,40) while scene_surface() keeps pure (255,0,0).
        require(game->scene_surface().rgb==Bytes({255,0,0}),
            "scene_surface() was polluted by UI message plane");
        const auto pc_sav=game->export_presented_pc_save();
        const auto sav_preview=scene::GameSession::inspect_pc_save(pc_sav,64*1024);
        require(!sav_preview.pixels.empty() && sav_preview.pixels[0]==0xff00dc28U &&
            sav_preview.pixels.back()==0xff00dc28U,
            "export_pc_save MINICG did not capture single-pass composed Story frame");

        // Advance to Line 2 on static BG while stale Line 1 plane is still in PlaneMailbox:
        // R1 must NOT blend stale Line 1 plane onto Line 2!
        scene::InputState tap;tap.advance=true;
        require(game->step_frame(16,tap).wait==scene::Wait::Dialogue,"did not advance to second line");
        const auto key2=game->expected_plane_key();
        require(!scene::scene_plane_key_matches(key1_substate,key2) && key2[1]==2,
            "line 2 did not advance expected_plane_key sequence");
        const auto before_pending_save=game->snapshot();
        const auto pending_save=scene::GameSession::inspect_pc_save(game->export_presented_pc_save(),64*1024);
        require(!pending_save.pixels.empty() && pending_save.pixels[0]==0xff000000U &&
            game->snapshot()==before_pending_save,"unpresented save reused a stale thumbnail or changed the scene");
        require(compositor->present(*game,false,true,submit)==Outcome::SkippedPending &&
            compositor->skipped_ticks()==1,
            "line 2 tick 1 did not skip stale line 1 UI plane");
        for (unsigned tick=0;tick<60;++tick)
            require(compositor->present(*game,false,true,submit)==Outcome::SkippedPending &&
                submit_count==2 && submitted.rgb==Bytes({0,220,40}) &&
                compositor->presented_plane_key()==key1_substate,
                "pending line 2 replaced the last complete line 1 frame");

        // Push Line 2 plane (20,40,210,255) on tick 2 -> presents immediately (only 1 skipped tick, 0 warnings).
        const std::array<Byte,4> blue_ui{20,40,210,255};
        const std::array<Byte,4> yellow_cursor{240,220,0,255};
        ui_token->push(blue_ui.data(),4,1,1,key2,true,yellow_cursor.data(),4);
        require(compositor->present(*game,false,true,submit)==Outcome::Presented &&
            compositor->skipped_ticks()==0 && warnings.size()==2 &&
            submitted.rgb==Bytes({240,220,0}),
            "line 2 matching plane did not present cleanly");
        require(game->surface().rgb==Bytes({20,40,210}),
            "floating cursor leaked into the clean capture frame");
        const auto clean_preview=scene::GameSession::inspect_pc_save(game->export_presented_pc_save(),64*1024);
        require(!clean_preview.pixels.empty() && clean_preview.pixels[0]==0xff1428d2U,
            "save preview captured display-only floating controls");
        require(compositor->present(*game,true,true,submit)==Outcome::Presented &&
            submitted.rgb==Bytes({240,220,0}),"clean capture removed floating controls from the next display");

        // Advance into PREPAREOVERRAP + OVERLAP (to tiny_green 0,255,0) with ZERO OverlapCapture callback:
        // Wipe frame 0 must start strictly from S_clean = (20,40,210)!
        require(game->step_frame(16,tap).wait==scene::Wait::Overlap,"did not enter overlap");
        require(compositor->present(*game,false,true,submit)==Outcome::Presented &&
            submitted.rgb==Bytes({20,40,210}),
            "OVERLAP frame 0 did not start from S_clean=(20,40,210)");

        // Concurrent producer/consumer + post-close detached token UAF safety.
        std::thread producer([token=ui_token,key2]{
            for (int i=0;i<64;++i) {
                const std::array<Byte,4> px{static_cast<Byte>(i),10,20,255};
                auto k=key2;k[5]=i;
                token->push(px.data(),4,1,1,k,true);
            }
        });
        for (int i=0;i<16;++i) (void)compositor->present(*game,false,true,submit);
        producer.join();

        // Simulate FN(close): detach mailbox and destroy GameSession + StoryCompositor while UI retains ui_token.
        ui_token->set_attached(false);
        compositor.reset();
        game.reset();
        std::thread late_ui([token=ui_token,key2]{
            const std::array<Byte,4> px{99,88,77,255};
            token->push(px.data(),4,1,1,key2,true);
            token->push(nullptr,0,0,0,key2,false);
        });
        late_ui.join();
        require(!ui_token->attached() && !ui_token->snapshot().has_plane,
            "detached PlaneMailbox retained pixels or attached state after close");
    });
    suite.test("Scene-only PC thumbnails keep the presented GET buffer intact",[]{
        Model model;
        model.extra_messages={"First line","Second line"};
        model.code.image(0,1);
        model.code.number(effect,{0,0});
        model.code.number(effect,{15,73});
        model.code.print(1,0);
        model.code.print(2,1);
        model.code.end();
        TempGame temp(model);
        temp.text("init/game.xtx","layerExpand 16\nmessageMiniCGNoMessageFlag 1\n");
        temp.write("dwq/red.dwq",asset("tiny_red"));
        scene::GameSession game(temp.root,test_options());
        require(game.step_frame(0).wait==scene::Wait::Dialogue,"GET fixture did not reach dialogue");
        scene::StoryCompositor compositor;
        const auto& mailbox=compositor.mailbox();
        mailbox->set_attached(true);
        const std::array<Byte,4> dialogue{10,220,10,255};
        mailbox->push(dialogue.data(),4,1,1,game.expected_plane_key(),true);
        using Outcome=scene::StoryCompositor::PresentOutcome;
        require(compositor.present(game,true,true,[](const auto& frame){return frame.rgb==Bytes({10,220,10});})==
            Outcome::Presented,"GET fixture did not submit its dialogue frame");
        const auto before_save=game.snapshot();
        const auto save=scene::GameSession::inspect_pc_save(game.export_presented_pc_save(),64*1024);
        require(!save.pixels.empty() && save.pixels[0]==0xffff0000U,
            "messageMiniCGNoMessageFlag did not use the scene-only thumbnail");
        require(game.snapshot()==before_save,"exporting a PC thumbnail changed the GET buffer or render state");
        scene::InputState tap;tap.advance=true;
        require(game.step_frame(16,tap).wait==scene::Wait::Dialogue,"GET fixture did not advance");
        const auto before_pending_save=game.snapshot();
        const auto pending=scene::GameSession::inspect_pc_save(game.export_presented_pc_save(),64*1024);
        require(!pending.pixels.empty() && pending.pixels[0]==0xff000000U && game.snapshot()==before_pending_save,
            "export used a stale scene-only thumbnail or changed the pending GET buffer");
    });
    suite.test("Single-pass StoryCompositor + PlaneMailbox acceptance on local DeadEndAegis [zh] and [zht]",[]{
        const std::filesystem::path dea_root="/mnt/c/Users/a7188/Desktop/\xe9\xad\x94\xe6\xb3\x95\xe5\xb0\x91\xe5\xa5\xb3\xe6\xb6\x88\xe8\x80\x97\xe6\x88\x98\xe7\xba\xbf \xe6\xad\xbb\xe7\xbb\x88\xce\xa9\xe7\xa5\x9e\xe7\x9b\xbe";
        for (const char* edition:{"DeadEndAegis [zh]","DeadEndAegis [zht]"}) {
            const auto game_dir=dea_root/edition;
            if (!std::filesystem::exists(game_dir/"init/game.xtx")) continue;
            scene::SessionOptions options;
            options.audio.enabled=false;
            options.queue_audio_events=false;
            // Inspect real files without rewriting the player's older config.
            if (const auto cached=scene::pc::read_save_layout(game_dir)) {
                auto layout=std::make_shared<scene::pc::DirectorySaveLayout>(cached->layout);
                layout->extension_code_base=scene::pc::executable_save_layout(game_dir).extension_code_base;
                options.save_layout=std::move(layout);
            }
            scene::GameSession game(game_dir,options);
            const auto cfg=game.shared_config_snapshot();
            require(cfg.render_layer_count==32 && cfg.screen_width==1280 && cfg.screen_height==720,
                std::string(edition)+": expected 32-layer 1280x720 configuration");

            scene::StoryCompositor compositor;
            auto mailbox=compositor.mailbox();
            mailbox->set_attached(true);
            emberfall::render::Surface last_frame;
            const auto submit=[&](const emberfall::render::Surface& s){
                last_frame=s;
                return true;
            };

            scene::InputState input;
            input.play_movies=false;
            bool reached_dialogue=false;
            for (int step=0;step<240;++step) {
                const auto& st=game.step_frame(16,input);
                input.advance=(st.wait==scene::Wait::Draw || st.wait==scene::Wait::Overlap);
                if (st.wait==scene::Wait::Dialogue) {
                    reached_dialogue=true;
                    break;
                }
                (void)compositor.present(game,step==0,true,submit);
            }
            require(reached_dialogue,std::string(edition)+": dea_00_00 did not reach first dialogue line");

            const auto expected_key=game.expected_plane_key();
            const unsigned w=static_cast<unsigned>(cfg.screen_width);
            const unsigned h=static_cast<unsigned>(cfg.screen_height);
            std::vector<Byte> ui_rgba(std::size_t{w}*h*4,0);
            // Paint an opaque UI marker strip near bottom-center (x=640, y=660).
            const std::size_t marker_px=(std::size_t{660}*w+640)*4;
            ui_rgba[marker_px]=12;ui_rgba[marker_px+1]=234;ui_rgba[marker_px+2]=56;ui_rgba[marker_px+3]=255;
            mailbox->push(ui_rgba.data(),std::size_t{w}*4,w,h,expected_key,true);

            const auto outcome=compositor.present(game,true,true,submit);
            require(outcome==scene::StoryCompositor::PresentOutcome::Presented &&
                compositor.skipped_ticks()==0 &&
                compositor.presented_plane_key()==expected_key,
                std::string(edition)+": single-pass StoryCompositor failed to present dialogue frame");

            const std::size_t rgb_idx=(std::size_t{660}*w+640)*3;
            const auto& clean_scene=game.scene_surface();
            require(last_frame.width==w && last_frame.height==h && clean_scene.width==w && clean_scene.height==h,
                std::string(edition)+": unexpected surface dimensions");
            // Unless Slot 31 opaque pixel covers (640,660), composed frame shows UI marker while scene_surface does not.
            const auto& slot31=game.layers()[31];
            if (!slot31.enabled) {
                require(last_frame.rgb[rgb_idx]==12 && last_frame.rgb[rgb_idx+1]==234 && last_frame.rgb[rgb_idx+2]==56 &&
                    (clean_scene.rgb[rgb_idx]!=12 || clean_scene.rgb[rgb_idx+1]!=234 || clean_scene.rgb[rgb_idx+2]!=56),
                    std::string(edition)+": UI marker missing from composed frame or leaked into scene_surface");
            }

            // Native snapshot_version=16 and PC .sav export remain 100% intact.
            const auto snap=game.snapshot();
            require(!snap.empty(),std::string(edition)+": snapshot() returned empty bytes");
            const auto sav=game.export_pc_save();
            const auto preview=scene::GameSession::inspect_pc_save(sav,256*1024);
            require(preview.width>0 && preview.height>0 &&
                preview.pixels.size()==static_cast<std::size_t>(preview.width)*static_cast<std::size_t>(preview.height),
                std::string(edition)+": PC .sav MINICG export failed");
        }
    });
    suite.test("listenbgmmode and listenbgmnumber bind to GameSession and drive ListenBGM backscripts",[]{
        // Synthetic ListenBGM backscript:
        //   if (mode == 8 && listenbgmmode == 1) { if (listenbgmnumber == 23) load green; else load red; }
        //   elsif (listenbgmmode == 2) clear_all;
        //   else load red;
        // var.fxf indices: 0=mode, 1=listenbgmmode, 2=listenbgmnumber.
        Model bg;
        bg.code.add({12,control,0x55560002U,0xa0000000U,7,
            0x80000000U,0x90000008U,0xa500003dU,
            0x80000001U,0x90000001U,0xa500003dU,0xa3000026U});
        bg.code.add({4,control,0xa000007bU,31});
        bg.code.add({8,control,0x55560002U,0xa0000000U,3,0x80000002U,0x90000017U,0xa500003dU});
        bg.code.image(0,2); // green
        bg.code.add({3,control,0x55560004U});
        bg.code.image(0,1); // red
        bg.code.add({3,control,0x55560013U});
        bg.code.add({3,control,0xa000007dU});
        bg.code.add({8,control,0x55560003U,0xa0000000U,3,0x80000001U,0x90000002U,0xa500003dU});
        bg.code.number(clear_all,{}); // black
        bg.code.add({3,control,0x55560004U});
        bg.code.image(0,1); // red
        bg.code.add({3,control,0x55560013U});
        bg.code.number(effect,{0,0});
        bg.code.present(1);
        bg.code.end();

        TempGame temp(single(1));
        temp.write("spt/backspt.spt",script(bg));
        temp.write("dwq/red.dwq",asset("tiny_red"));
        temp.write("dwq/green.dwq",asset("tiny_green"));
        const std::string var_names="mode,listenbgmmode,listenbgmnumber,\r\n";
        Bytes var_fxf(var_names.begin(),var_names.end());
        for(auto& b:var_fxf) b^=0xffU;
        temp.write("spt/var.fxf",var_fxf);
        auto opts=test_options();opts.width=1;opts.height=1;
        scene::GameSession game(temp.root,opts);
        const auto check_rgb=[&](int mode,int number,const Bytes& expected,const char* label){
            game.set_listen_bgm_param(mode,number);
            require(game.named_variable("listenbgmmode")==mode && game.named_variable("listenbgmnumber")==number,
                std::string(label)+": named_variable mismatch");
            game.start_ui_background("backspt",static_cast<int>(nnn::RuntimeMode::ListenBgm),true);
            game.step_ui_background({},false);
            require(game.surface().rgb==expected,std::string(label)+": rendered pixel mismatch");
        };
        check_rgb(0,1,Bytes{255,0,0},"stopped");
        check_rgb(1,23,Bytes{0,255,0},"playing track 23");
        check_rgb(1,5,Bytes{255,0,0},"playing other track");
        check_rgb(2,23,Bytes{0,0,0},"paused track 23");
    });
    std::cout<<"SCENE RESULT "<<suite.passed<<" passed, "<<suite.failed<<" failed\n";return suite.failed==0?0:1;
}
