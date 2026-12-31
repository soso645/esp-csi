// Movement meter, trigger sliders and teaching buttons, shared by both pages.
const SCALE = 12;   // the right-hand end of the meter
const NAMES = { still: 'Still', move: 'Small movement', walk: 'Walking',
  calibrating: 'Calibrating', offline: "Can't reach the ESP32" };

document.head.insertAdjacentHTML('beforeend', `<style>
#controls{max-width:640px}
#controls h2{font-size:20px;margin:26px 0 8px}
#meter{position:relative;height:28px;background:#1a2421;border-radius:8px;overflow:hidden}
#fill{height:100%;width:0;background:#6fd6b0}
#meter i{position:absolute;top:0;bottom:0;width:3px;background:#ffb84d}
#meter i+i{background:#ff7a59}
#controls label.s{display:grid;grid-template-columns:1fr 76px;gap:6px 12px;margin:14px 0;align-items:center}
#controls label.s span{grid-column:1/-1}
#controls input[type=range]{width:100%;height:32px;accent-color:#ffb84d}
#controls input[type=number],#controls select{font:inherit;padding:8px;border-radius:8px;border:1px solid #6b7d76;box-sizing:border-box}
#controls button{font:inherit;padding:12px 16px;border:0;border-radius:8px;background:#2c3b36;color:#e8efec}
#controls button.done{background:#1f5a45}
.btns{display:flex;gap:10px;flex-wrap:wrap}
</style>`);

document.getElementById('controls').innerHTML = `
<h2 id="now">Connecting</h2>
<div id="meter"><div id="fill"></div><i id="m1"></i><i id="m2"></i></div>
<p id="nums"></p>
<label class="s"><span>Movement trigger: above this counts as moving</span>
<input type="range" id="r1" min="0.1" max="${SCALE}" step="0.05"><input type="number" id="n1" min="0.05" max="50" step="0.05" aria-label="Movement trigger number"></label>
<label class="s"><span>Walking trigger: above this counts as walking</span>
<input type="range" id="r2" min="0.1" max="${SCALE}" step="0.05"><input type="number" id="n2" min="0.05" max="50" step="0.05" aria-label="Walking trigger number"></label>
<div class="btns"><button id="auto">Use automatic triggers</button></div>
<h2>Teach it arms and walking</h2>
<p>Stand where the camera can't see you. Record all three: tap one, get ready for 6 seconds, then keep doing it for 12.</p>
<div class="btns"><button data-k="still">1. Stand still</button><button data-k="arms">2. Move arms only</button><button data-k="walk">3. Walk around</button></div>
<p id="teach" role="status"></p>
<h2>Leaving the picture</h2>
<label>When I disappear, I turn <select id="turn"><option value="auto">the way I was going</option><option value="left">left in the picture</option><option value="right">right in the picture</option></select></label>`;

const el = id => document.getElementById(id);
export const send = (name, data) => fetch(name, { method: 'POST',
  headers: { 'X-Tracker': '1', 'Content-Type': 'application/json' }, body: JSON.stringify(data) });

let held = 0;   // don't overwrite a slider while it's being changed
for (const [n, key] of [[1, 'trigger'], [2, 'walk']]) {
  el('r' + n).oninput = e => { held = Date.now(); el('n' + n).value = e.target.value; };
  el('n' + n).oninput = () => { held = Date.now(); };
  const save = e => { held = Date.now(); if (+e.target.value > 0) send('settings', { [key]: +e.target.value }); };
  el('r' + n).onchange = save;
  el('n' + n).onchange = save;
}
el('auto').onclick = () => { held = 0; send('settings', { manual: false }); };
el('turn').onchange = e => send('settings', { turn: e.target.value });
const teach = document.querySelectorAll('[data-k]');
teach.forEach(b => b.onclick = () => send('learn', { kind: b.dataset.k }));

const DO = { still: 'stand still', arms: 'move only your arms', walk: 'walk around' };

export async function poll(onState) {
  let s = null;
  try {
    const r = await fetch('state');
    if (r.ok) s = await r.json();
  } catch {}
  if (!s) el('now').textContent = 'Lost connection to the Mac';
  else {
    el('now').textContent = NAMES[s.state] + (s.state === 'calibrating' ? `: stay out for ${s.left}s` : '');
    const pc = v => Math.min(100, v / SCALE * 100) + '%';
    el('fill').style.width = pc(s.level); el('m1').style.left = pc(s.trigger); el('m2').style.left = pc(s.walk);
    el('nums').textContent = `Level ${s.level.toFixed(2)}, triggers ${s.manual ? 'set by you' : 'automatic'}`;
    if (Date.now() - held > 1500) {
      el('r1').value = s.trigger; el('r2').value = s.walk;
      if (document.activeElement !== el('n1')) el('n1').value = s.trigger.toFixed(2);
      if (document.activeElement !== el('n2')) el('n2').value = s.walk.toFixed(2);
    }
    if (document.activeElement !== el('turn')) el('turn').value = s.turn;
    teach.forEach(b => { b.disabled = !!s.learn; b.classList.toggle('done', s.learned.includes(b.dataset.k)); });
    el('teach').textContent = s.learn
      ? `${s.learn.waiting ? 'Get ready to' : 'Recording, keep going:'} ${DO[s.learn.kind]} (${s.learn.left}s)` : s.note;
  }
  onState(s);
  setTimeout(() => poll(onState), 200);
}
