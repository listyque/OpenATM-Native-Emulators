/* Diagnostic build only. One writer per record. The GL thread can
 * finish a scene one tick before presenting it. Preserve its guest ID. */
struct RenderTrace {
    W scene,vi,interval,callback,build,wait,submit,draws,triangles,vertices,
      loads,hits,uploads,bytes,parts,clears,programs,blend,depth,fences,fence_us;
    U start,end,present;
};
extern struct RenderTrace *gl_trace;
U trace_us(void);
U trace_cpu(void);
void trace_audio(U start,int abi);
