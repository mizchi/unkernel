// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi

import {nv12ToBgrx} from '../../../js/core/va.ts';
for (const [w,h] of [[1280,720],[1920,1080]]) {
 const src = new Uint8Array(w*h*1.5), dst = new Uint8Array(w*h*4);
 let seed=12345;
 for (let i=0;i<src.length;i++) { seed=(Math.imul(seed,1664525)+1013904223)|0; src[i]=seed>>>24; }
 const conv={bt601:false,inFull:false,outFull:true};
 const run=()=>nv12ToBgrx(src,w,h,w,w*h,dst,w,h,conv);
 for(let i=0;i<25;i++) run();
 const samples=[];
 for(let s=0;s<5;s++) {
   const start=performance.now();
   for(let i=0;i<20;i++) run();
   samples.push((performance.now()-start)/20);
 }
 console.log(w,h,samples.sort((a,b)=>a-b)[2].toFixed(3));
}
