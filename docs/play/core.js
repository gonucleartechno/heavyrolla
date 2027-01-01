// HEAVY ROLLA's WebAssembly (web/play.c), used by the page and by the audio worklet.
globalThis.HeavyRolla = class {
  constructor(module, pack, spots, seed) {
    // Nothing of the system is used: any import only has to exist.
    const imports = {};
    for (const { module: m, name } of WebAssembly.Module.imports(module)) (imports[m] ||= {})[name] = () => 0;
    const x = this.x = new WebAssembly.Instance(module, imports).exports;
    x._initialize?.();
    this.sector = 4096;
    const flash = x.hr_flash(), size = x.hr_flash_size(), bytes = new Uint8Array(x.memory.buffer);
    bytes.fill(0xff, flash, flash + size);
    bytes.set(new Uint8Array(pack), flash);
    this.spotsAt = flash + size - this.sector;            // the FM-1's last sector: the saved spots
    if (spots && spots.length === this.sector) bytes.set(spots, this.spotsAt);
    x.hr_start(seed >>> 0);
    this.sound = new Float32Array(x.memory.buffer, x.hr_sound(), 128);
    this.pictures = 0; this.saves = this.state()[10];
  }
  // 128 samples into this.sound. True when there is a new picture.
  run() {
    const n = this.x.hr_run();
    if (n === this.pictures) return false;
    this.pictures = n;
    return true;
  }
  screen() { return new Uint16Array(this.x.memory.buffer, this.x.hr_screen(), 57600).slice(); }
  // 0-3 the FX knobs (-100..100), 4 tempo, 5 blend, 6 colour, 7 playing, 8 and 9 lights, 10 saves, 11 past the logo
  state() { return new Int32Array(this.x.memory.buffer, this.x.hr_state(), 12).slice(); }
  // The saved spots, if they changed since the last call.
  saved(state) {
    if (state[10] === this.saves) return null;
    this.saves = state[10];
    return new Uint8Array(this.x.memory.buffer, this.spotsAt, this.sector).slice();
  }
  input(m) { if (m.turn) this.x.hr_turn(m.turn[0], m.turn[1]); else if (m.hold) this.x.hr_hold(m.hold[0], m.hold[1]); }
};
