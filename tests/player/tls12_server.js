// Servidor HLS local por HTTPS para conferir a queda do VLC com TLS False Start
// (ver "Queda do VLC em HTTPS" no ARQUITETURA.md). Precisa do Node e do openssl.
//
//   node tls12_server.js <pasta> <porta> [opcoes]
//     <pasta>     recebe os certificados (criados na 1a vez) e precisa ter seg.ts (~10 s de TS)
//     --tls13     TLS 1.3 em vez de 1.2           --http1    sem HTTP/2
//     --ecdhe     recusa quem nao oferece ECDHE   --segmentos=<porta>  segmentos e chave AES em outro servidor
//
// O VLC tem de confiar na CA de teste: --gnutls-dir-trust=<pasta>\ca (so em copia de teste).
// Sem o contorno, h2 + TLS 1.2 derruba o VLC 3.0.21 e 3.0.24 em segundos. Se numa versao
// nova isso nao acontecer mais, VlcPlayer::kNoFalseStart pode sair.
const { execFileSync } = require('child_process');
const crypto = require('crypto'), fs = require('fs'), http2 = require('http2'), https = require('https'), net = require('net'), path = require('path');

const [, , dir, port, ...flags] = process.argv;
const has = f => flags.includes(f);
const segmentPort = (flags.find(f => f.startsWith('--segmentos=')) || '').split('=')[1];
const file = f => path.join(dir, f);

if (!fs.existsSync(file('c.pem'))) {
  const ssl = (...a) => execFileSync('openssl', a, { stdio: 'ignore', cwd: dir });
  fs.mkdirSync(file('ca'), { recursive: true });
  fs.writeFileSync(file('e.txt'), 'subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n');
  ssl('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'ca.key', '-out', 'ca/ca.pem', '-days', '30', '-subj', '/CN=dfiptv-teste-local', '-addext', 'basicConstraints=critical,CA:TRUE');
  ssl('req', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'k.pem', '-out', 'r.csr', '-subj', '/CN=localhost');
  ssl('x509', '-req', '-in', 'r.csr', '-CA', 'ca/ca.pem', '-CAkey', 'ca.key', '-CAcreateserial', '-out', 'c.pem', '-days', '30', '-extfile', 'e.txt');
}

const key = Buffer.from('0123456789abcdef'), iv = Buffer.alloc(16);
const plain = fs.readFileSync(file('seg.ts'));
const cipher = crypto.createCipheriv('aes-128-cbc', key, iv);
const encrypted = Buffer.concat([cipher.update(plain), cipher.final()]);
const base = segmentPort ? `https://localhost:${segmentPort}/` : '';

function answer(url) {
  if (url.includes('master')) return ['application/x-mpegURL', '#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=848x480\nv.m3u8\n'];
  if (url.includes('.key')) return ['application/octet-stream', key];
  if (url.includes('.ts')) return ['video/mp2t', encrypted];
  const n = Math.floor(Date.now() / 10000);
  let s = `#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:10\n#EXT-X-MEDIA-SEQUENCE:${n}\n#EXT-X-KEY:METHOD=AES-128,URI="${base}k.key",IV=0x${iv.toString('hex')}\n`;
  for (let i = 0; i < 4; i++) s += `#EXT-X-DISCONTINUITY\n#EXTINF:10,\n${base}s${n + i}.ts\n`;
  return ['application/x-mpegURL', s];
}

const count = {};
const handler = (q, r) => {
  const [type, body] = answer(q.url);
  const kind = q.url.split('?')[0].split('.').pop();
  count[kind] = (count[kind] || 0) + 1;
  r.writeHead(200, { 'content-type': type });
  r.end(body);
};
const version = has('--tls13') ? 'TLSv1.3' : 'TLSv1.2';
const options = {
  key: fs.readFileSync(file('k.pem')), cert: fs.readFileSync(file('c.pem')), minVersion: version, maxVersion: version,
  ...(has('--ecdhe') ? { ciphers: 'ECDHE-RSA-AES128-GCM-SHA256' } : {}),
};
const server = has('--http1') ? https.createServer(options, handler) : http2.createSecureServer({ ...options, allowHTTP1: true }, handler);
server.on('session', s => s.on('error', () => {}));
for (const e of ['sessionError', 'clientError', 'tlsClientError']) server.on(e, () => {});
process.on('uncaughtException', () => {});

// 1 ms de atraso no que sai do servidor, como numa rede: abre a janela da corrida.
server.listen(0, '127.0.0.1', () => {
  const inner = server.address().port;
  for (const host of ['127.0.0.1', '::1'])
    net.createServer(client => {
      const up = net.connect(inner, '127.0.0.1');
      client.setNoDelay(); up.setNoDelay();
      client.on('data', d => up.write(d));
      up.on('data', d => setTimeout(() => client.destroyed || client.write(d), 1));
      for (const [a, b] of [[client, up], [up, client]]) { a.on('error', () => {}); a.on('close', () => setTimeout(() => b.destroy(), 6)); }
    }).listen(+port, host);
  console.log(`https://localhost:${port}/master.m3u8  ${version}`);
});
setInterval(() => console.log(JSON.stringify(count)), 5000).unref();
setTimeout(() => process.exit(0), 60 * 60000);
