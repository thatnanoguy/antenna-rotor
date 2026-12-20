// Antenna rotor relay: serves the web page and passes messages between
// the browsers and the ESP8266 over WebSockets.
//
//   browser -> server -> ESP : hold:cw  hold:ccw  stop  home  goto:<deg>  set:<deg>  df:sweep
//                              freq:<Hz>  bw:<Hz>  meas:1  meas:0        (receiver; no driving lock)
//   ESP -> server -> browser : a:<angle>
//                              g:run:<target>  g:done:<angle>  g:miss:<angle>  g:fail:<why>  g:cancel
//                              d:link:0|1  d:idn:<text>  d:freq:<Hz>  d:bw:<Hz>  d:meas:0|1  d:err:<text>
//                              s:home s:run s:peak:<a>,<l> s:done:<a>,<l> s:fail:<why> s:cancel   (signal sweep)
//                              m:<angle>,<level>                          (one reading per second)
//   server -> browser        : esp:1  esp:0  err:busy

const http = require('http');
const fs = require('fs');
const path = require('path');
const { WebSocketServer } = require('ws');

const PORT     = process.env.PORT || 80;
const USER_KEY = process.env.USER_KEY || 'change-me';       // for people
const ESP_KEY  = process.env.ESP_KEY  || 'change-me-too';   // for the rotor
const LOCK_MS  = 1500;   // one person drives at a time; lock lasts this long after their last command
const SWEEP_LOCK_MS = 300000;  // a signal sweep (home + sweep + go to peak) can take a few minutes
const GOAL_LOCK_MS = 120000;   // a go-to keeps the lock until the ESP reports it has finished

const server = http.createServer((req, res) => {
  const url = req.url.split('?')[0];
  if (url === '/' || url === '/index.html') {
    fs.readFile(path.join(__dirname, 'public', 'index.html'), (err, data) => {
      if (err) { res.writeHead(500); return res.end('error'); }
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-cache' });
      res.end(data);
    });
  } else {
    res.writeHead(404); res.end('not found');
  }
});

const wss = new WebSocketServer({ server, perMessageDeflate: false, maxPayload: 256 });

let esp = null;                 // the rotor's socket
let lastAngle = 'a:0.0';        // so new visitors see a value immediately
let controller = null;          // browser currently allowed to drive
let controllerUntil = 0;
let goalLock = false;           // true while the controller's go-to is running

const open = s => s && s.readyState === 1;
const browsers = () => [...wss.clients].filter(c => c.role === 'browser' && open(c));
const toBrowsers = msg => browsers().forEach(c => c.send(msg));
const CMD = /^(hold:(cw|ccw)|stop|home|goto:-?\d+(\.\d+)?|set:-?\d+(\.\d+)?|freq:\d{1,10}|bw:\d{1,9}|meas:[01]|df:sweep)$/;
const RX_CMD = /^(freq:|bw:|meas:)/;            // receiver settings: anyone may send these, no driving lock
const D_KEY = /^d:([a-z]+):?/;                  // d:freq:..., d:idn:... -> remember the latest of each kind
const dState = new Map();                       // latest d: message per kind, replayed to new visitors
let lastReading = null;                         // latest m: message
const GOAL_END = /^(g:(done|miss|fail|cancel)|s:(done|fail|cancel))/;   // go-to or sweep finished

wss.on('connection', (sock, req) => {
  req.socket.setNoDelay(true);                    // send small messages immediately
  const key = new URL(req.url, 'http://x').searchParams.get('key');
  sock.isAlive = true;
  sock.on('pong', () => { sock.isAlive = true; });
  sock.on('error', () => {});

  if (key === ESP_KEY) {
    sock.role = 'esp';
    if (esp && esp !== sock) esp.terminate();     // a reconnect replaces the old link
    esp = sock;
    console.log('rotor connected');
    toBrowsers('esp:1');
    sock.on('message', data => {
      const m = data.toString();
      if (m.startsWith('a:')) { lastAngle = m; toBrowsers(m); }
      else if (m.startsWith('d:')) {              // receiver status
        const k = D_KEY.exec(m);
        if (k && k[1] !== 'err') dState.set(k[1], m);
        toBrowsers(m);
      }
      else if (m.startsWith('m:')) { lastReading = m; toBrowsers(m); }
      else if (m.startsWith('g:') || m.startsWith('s:')) {   // go-to / sweep progress: pass it on, free the lock when it ends
        toBrowsers(m);
        if (goalLock && GOAL_END.test(m)) { goalLock = false; controllerUntil = Date.now() + 500; }
      }
    });
    sock.on('close', () => {
      if (esp === sock) {
        esp = null; goalLock = false; controllerUntil = 0; dState.clear(); lastReading = null;
        console.log('rotor disconnected'); toBrowsers('esp:0');
      }
    });

  } else if (key === USER_KEY) {
    sock.role = 'browser';
    console.log('browser connected (' + browsers().length + ' total)');
    sock.send(open(esp) ? 'esp:1' : 'esp:0');
    sock.send(lastAngle);
    for (const m of dState.values()) sock.send(m);
    if (lastReading) sock.send(lastReading);
    sock.on('message', data => {
      const m = data.toString();
      if (!CMD.test(m)) return;
      const now = Date.now();
      if (RX_CMD.test(m)) {                       // receiver settings never touch the driving lock
        if (open(esp)) esp.send(m); else sock.send('esp:0');
        return;
      }
      if (m !== 'stop') {                         // anyone may stop; only one may drive
        if (controller && controller !== sock && open(controller) && now < controllerUntil) {
          sock.send('err:busy');
          return;
        }
        const isGoal = m.startsWith('goto:') || m === 'home' || m === 'df:sweep';
        controller = sock;
        goalLock = isGoal;
        controllerUntil = now + (m === 'df:sweep' ? SWEEP_LOCK_MS : isGoal ? GOAL_LOCK_MS : LOCK_MS);
      }
      if (open(esp)) esp.send(m);
      else { goalLock = false; controllerUntil = 0; sock.send('esp:0'); }
    });
    sock.on('close', () => {
      if (controller === sock) { controller = null; if (open(esp)) esp.send('stop'); }
    });

  } else {
    sock.close(4001, 'bad key');
  }
});

// Drop connections that have silently died
setInterval(() => {
  for (const c of wss.clients) {
    if (!c.isAlive) { c.terminate(); continue; }
    c.isAlive = false;
    c.ping();
  }
}, 10000);

server.listen(PORT, () => console.log('rotor server on port ' + PORT));
