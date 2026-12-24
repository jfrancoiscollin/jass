#pragma once
#include "board.hpp"
#include "bitboard.hpp"
#include <array>
namespace jass::distance {
constexpr int delta(int a,int b){return a>b?a-b:b-a;}
struct Tables {
 std::array<std::array<Bitboard,10>,51> balls{};
 std::array<std::array<uint8_t,51>,51> dist{};
 constexpr Tables(){
  for(int s=1;s<=50;s++)for(int t=1;t<=50;t++){
   int r=delta(row_of(s),row_of(t)),c=delta(col_of(s),col_of(t)),d=r>c?r:c;
   dist[s][t]=d;
   for(int k=d;k<10;k++)balls[s][k]|=square_bb(t);
  }
 }
};
inline constexpr Tables tab{};
inline int ref(Square s,Bitboard b){int best=9;while(b){Square t=pop_lsb(b);int r=delta(row_of(s),row_of(t)),c=delta(col_of(s),col_of(t));int d=r>c?r:c;if(d<best)best=d;}return best;}
inline int linear(Square s,Bitboard b){for(int d=0;d<9;d++)if(tab.balls[s][d]&b)return d;return 9;}
inline int binary(Square s,Bitboard b){int lo=0,hi=9;while(lo<hi){int d=(lo+hi)/2;if(tab.balls[s][d]&b)hi=d;else lo=d+1;}return lo;}
inline int hybrid(Square s,Bitboard b){if(!b)return 9; if(!(b&(b-1)))return tab.dist[s][pop_lsb(b)];if(tab.balls[s][1]&b)return (tab.balls[s][0]&b)?0:1; if(tab.balls[s][2]&b)return 2;int lo=3,hi=9;while(lo<hi){int d=(lo+hi)/2;if(tab.balls[s][d]&b)hi=d;else lo=d+1;}return lo;}
}
