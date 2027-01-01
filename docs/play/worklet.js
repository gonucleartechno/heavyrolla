// Runs the whole of HEAVY ROLLA on the browser's audio thread. core.js is loaded first.
registerProcessor("heavy-rolla", class extends AudioWorkletProcessor {
  constructor({ processorOptions: o }) {
    super();
    this.hr = new HeavyRolla(new WebAssembly.Module(o.wasm), o.pack, o.spots, o.seed);
    this.port.onmessage = e => this.hr.input(e.data);
  }
  process(_, [out]) {
    const hr = this.hr;
    for (let at = 0; at < out[0].length; at += 128) {
      if (hr.run()) {
        const state = hr.state(), screen = hr.screen(), spots = hr.saved(state);
        this.port.postMessage({ screen, state, spots }, [screen.buffer]);
      }
      for (const channel of out) channel.set(hr.sound, at);
    }
    return true;
  }
});
