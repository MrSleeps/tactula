#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Pure owner-loop raster; geometry is cached, no per-frame allocations.
namespace orb_raster {
constexpr unsigned angles=512, levels=64, distances=512, patterns=4;
constexpr unsigned paletteSize=levels*levels*patterns;
constexpr float pi=3.14159265358979323846f;
constexpr uint16_t background565=(1u<<11)|(2u<<5)|2u;

// Cache radius and angular bin. Mirror quadrants to limit one-time trig.
inline void geometry(uint32_t* map,unsigned side){
  for(unsigned y=0;y<(side+1)/2;++y)for(unsigned x=0;x<(side+1)/2;++x){
    const float dx=float(side-1-2*x),dy=float(side-1-2*y);
    const unsigned r=std::min(511u,unsigned(std::sqrt(dx*dx+dy*dy)*360.0f/side+0.5f));
    const unsigned a=unsigned(std::atan2(dy,dx)*float(angles)/(2*pi)+0.5f);
    const unsigned rx=side-1-x,ry=side-1-y;
    auto pack=[&](unsigned angle){return r|((angle&(angles-1))<<9);};
    map[ry*side+rx]=pack(a);map[ry*side+x]=pack(angles/2-a);
    map[y*side+x]=pack(angles/2+a);map[y*side+rx]=pack(angles-a);
  }
}
struct Ramps {
  uint8_t glow[distances]{},haze[distances]{};
  void init(){
    for(unsigned d=0;d<distances;++d){
      const float x=float(d);
      const float g=0.73f*std::exp(-x*x/24.0f)+0.20f*std::exp(-x*x/230.0f)
                    +0.11f*std::exp(-x*x/1152.0f);
      glow[d]=uint8_t(std::min(63,int(g*63+0.5f)));
      haze[d]=uint8_t(9.0f*std::exp(-x*x/30000.0f)+0.5f);
    }
  }
};
// Integrated phase and eased speed avoid phase jumps on a state transition.
struct Motion {
  float phase=0,drift=0,pulse=0,speed=1.05f,energy=0.022f;
  void advance(unsigned dt,unsigned state){
    const float seconds=std::min(dt,100u)*0.001f;
    const float target=state==2?1.7f:state==3?2.7f:1.05f;
    const float blend=std::min(1.0f,seconds*5.0f);
    speed+=(target-speed)*blend;energy+=((state==3?0.055f:0.022f)-energy)*blend;
    phase=std::fmod(phase+seconds*speed,2*pi);
    drift=std::fmod(drift+seconds*0.9f,2*pi);
    pulse=std::fmod(pulse+seconds*speed*2,2*pi);
  }
  void radii(uint16_t (&out)[2][angles])const{
    const float step=2*pi/angles;
    const float c3=std::cos(3*step),s3=std::sin(3*step),c5=std::cos(5*step),s5=std::sin(5*step);
    const float breathing=energy*std::sin(pulse);
    for(unsigned ring=0;ring<2;++ring){
      const float offset=ring*2.25f;
      float a=std::sin(phase+offset),b=std::cos(phase+offset);
      float c=std::sin(-drift+offset),d=std::cos(-drift+offset);
      for(unsigned i=0;i<angles;++i){
        out[ring][i]=uint16_t(245.0f*(1+0.085f*a+0.055f*c+breathing)+0.5f);
        const float a2=a*c3+b*s3,b2=b*c3-a*s3,c2=c*c5+d*s5,d2=d*c5-c*s5;
        a=a2;b=b2;c=c2;d=d2;
      }
    }
  }
};
// Ordered dithering creates intermediate RGB565 levels without temporal noise.
inline void palette(uint16_t* out,uint32_t primary,uint32_t secondary,bool dim){
  const unsigned bg[3]={9,10,18},scale=dim?77:255;
  for(unsigned a=0;a<levels;++a)for(unsigned b=0;b<levels;++b){
    const unsigned peak=std::max(a,b),white=peak>42?(peak-42)*3:0;
    unsigned channels[3];
    for(unsigned c=0;c<3;++c){
      const unsigned shift=16-8*c,p=(primary>>shift)&255,q=(secondary>>shift)&255;
      const unsigned light=(a*p+b*q+31)/63+white;
      channels[c]=std::min(255u,bg[c]+(light*scale+127)/255);
    }
    for(unsigned d=0;d<patterns;++d){
      const unsigned index=(a*levels+b)*patterns+d,threshold=d*2+1;
      if(!a&&!b){out[index]=background565;continue;}
      const unsigned r=std::min(31u,(channels[0]*31*8+threshold*255)/(255*8));
      const unsigned g=std::min(63u,(channels[1]*63*8+threshold*255)/(255*8));
      const unsigned bl=std::min(31u,(channels[2]*31*8+threshold*255)/(255*8));
      out[index]=uint16_t((r<<11)|(g<<5)|bl);
    }
  }
}
inline void render(uint16_t* pixels,const uint32_t* map,unsigned side,const uint16_t* colors,const Ramps& ramps,const Motion& motion){
  uint16_t radii[2][angles];motion.radii(radii);
  for(unsigned y=0;y<side;++y)for(unsigned x=0;x<side;++x){
    const unsigned pos=y*side+x,packed=map[pos],r=packed&511u,angle=packed>>9;
    const unsigned d1=unsigned(std::abs(int(r)-int(radii[0][angle]))),d2=unsigned(std::abs(int(r)-int(radii[1][angle])));
    const unsigned a=std::min(63u,unsigned(ramps.glow[d1])+ramps.haze[r]),b=ramps.glow[d2];
    const unsigned pattern=((x&1)<<1)^((y&1)*3);
    pixels[pos]=colors[(a*levels+b)*patterns+pattern];
  }
}
} // namespace orb_raster
