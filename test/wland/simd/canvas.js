// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi

const load = name => Uint8Array.from(atob(document.querySelector('#'+name).textContent.trim()), c=>c.charCodeAt(0));
try {
 const scalarModule = new WebAssembly.Module(load('baseline'));
 const imports = {};
 for (const {module,name,kind} of WebAssembly.Module.imports(scalarModule)) {
   if (kind !== 'function') throw Error(kind);
   (imports[module] ??= {})[name]=()=>{throw Error(name)};
 }
 const ex = new WebAssembly.Instance(scalarModule,imports).exports;
 const simd = new WebAssembly.Instance(new WebAssembly.Module(load('simd')), {env:{memory:ex.memory}}).exports.wland_swizzle;
 const ctx = document.querySelector('canvas').getContext('2d', {willReadFrequently:true});
 const w=696,h=468, n=w*h*4, ptr=ex.memory.buffer.byteLength;
 ex.memory.grow(Math.ceil(n/65536));
 const memory=new Uint8Array(ex.memory.buffer,ptr,n);
 const src = new Uint8Array(n);
 let rng=42;
 for(let i=0;i<n;i++) {rng=(Math.imul(rng,1664525)+1013904223)|0;src[i]=rng>>>24;}
 const image=new ImageData(new Uint8ClampedArray(ex.memory.buffer,ptr,n),w,h);
 function paint(fn,opaque) {
   memory.set(src);
   fn(ptr,w*4,ptr,w,h,opaque);
   ctx.putImageData(image,0,0);
 }
 for(const opaque of [0,1]) {
   paint(ex.wland_swizzle,opaque);
   const expected=ctx.getImageData(0,0,w,h).data;
   paint(simd,opaque);
   const got=ctx.getImageData(0,0,w,h).data;
   if(got.some((v,i)=>v!==expected[i])) throw Error('Canvas mismatch');
   if(opaque&&got.some((v,i)=>v!==(i%4===3?255:src[(i&~3)+(2-i%4)]))) throw Error('RGBA channel mismatch');
 }
 function time(fn,count) {
   const t=performance.now();
   for(let i=0;i<count;i++) paint(fn,1);
   return (performance.now()-t)/count;
 }
 const a=ex.wland_swizzle,b=simd,as=[],bs=[];
 time(a,100);time(b,100);
 for(let i=0;i<8;i++){
   if(i%2) {bs.push(time(b,150));as.push(time(a,150));}
   else {as.push(time(a,150));bs.push(time(b,150));}
 }
 const median=xs=>xs.sort((a,b)=>a-b)[xs.length/2];
 document.querySelector('pre').textContent=JSON.stringify({passed:true, browser:navigator.userAgent, scalarMs:median(as),simdMs:median(bs),w,h});
} catch(e) { document.querySelector('pre').textContent=JSON.stringify({error:e.stack}); }
