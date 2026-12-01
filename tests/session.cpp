#include "session.hpp"
#include <sstream>
#include <iostream>

int main() {
    kj::Session s;
    auto kit=kj::synthesize();
    for (int bpm : {40, 119, 240}) {
        s.bpm=bpm;
        for(int i=1;i<64;++i) {
            if(s.stepAt(s.frame(i))!=i || s.stepAt(s.frame(i)-1)!=i-1) return 1;
        }
    }
    s.tracks[0].velocity[33]=37;
    s.tracks[2].mute=true;
    s.tracks[1].gain=61;
    std::stringstream original, recovered;
    kj::save(original,s);
    kj::Session restored;
    if(!kj::load(original,restored)) return 2;
    kj::save(recovered,restored);
    if(original.str()!=recovered.str()) return 3;
    std::istringstream incomplete("KJSESSION 1 175 32");
    if(kj::load(incomplete,restored) || restored.bpm!=240) return 4;
    std::ostringstream wave;
    kj::wav(wave,s,kit);
    auto bytes=wave.str();
    if(bytes.size()!=44+4u*s.length() || bytes.substr(0,4)!="RIFF") return 5;
    std::vector<float> pcm(s.length());
    kj::render(s,kit,0,pcm.data(),s.length());
    if(*std::max_element(pcm.begin(),pcm.end())<0.1f) return 6;
    for(int i=0;i<s.length();++i) {
        uint16_t sample=uint16_t(int16_t(std::lround(pcm[i]*32767)));
        for(int ch=0;ch<2;++ch) {
            int offset=44+4*i+2*ch;
            if(uint8_t(bytes[offset])!=(sample&255) || uint8_t(bytes[offset+1])!=(sample>>8)) return 7;
        }
    }
    for(auto& t:s.tracks) t.mute=true;
    kj::render(s,kit,0,pcm.data(),s.length());
    if(std::any_of(pcm.begin(),pcm.end(),[](float v){return v!=0;})) return 8;
    std::cout<<"Session round trip, frame boundaries, stereo PCM and mute passed.\n";
}
