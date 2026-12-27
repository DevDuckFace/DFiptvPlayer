"""Testa o download do pacote da legenda contra um servidor local, sem internet e sem os arquivos reais.
Uso: python run_pack_tests.py <pack_harness.exe> <pasta temporária>"""
import hashlib, io, os, re, shutil, subprocess, sys, threading, time, zipfile
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

EXE, ROOT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
MB = 1 << 20
MODEL = os.urandom(MB) * 6
_z = io.BytesIO()
with zipfile.ZipFile(_z, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("LICENSE", "licença"); z.writestr("bin/motor.exe", os.urandom(300_000))
ZIP = _z.getvalue()
sha = lambda b: hashlib.sha256(b).hexdigest()
log, count, lock = {}, {}, threading.Lock()

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        # /<teste>/<modo>/<model|zip>
        _, test, mode, what = self.path.split("?")[0].split("/")
        data = MODEL if what == "model" else ZIP
        r = self.headers.get("Range")
        with lock:
            log.setdefault(test, []).append((what, r)); n = count[(test, what)] = count.get((test, what), 0) + 1
        start = int(re.match(r"bytes=(\d+)-", r)[1]) if r else 0
        def head(code, **h):
            self.send_response(code)
            for k, v in h.items(): self.send_header(k.replace("_", "-"), str(v))
            self.end_headers()
        if mode.isdigit(): return head(int(mode), Content_Length=0)
        if mode == "redir": return head(302, Location=f"/{test}/redir2/{what}?assinatura=a%2Fb&x=1", Content_Length=0)
        if mode == "redir2":
            if "assinatura=a%2Fb&x=1" not in self.path: return head(403, Content_Length=0)
            return head(302, Location=f"http://127.0.0.1:{PORT}/{test}/ok/{what}", Content_Length=0)
        if mode == "loop": return head(302, Location=self.path, Content_Length=0)
        if mode == "login":
            page = b"<html>entre na rede</html>"; head(200, Content_Length=len(page)); return self.wfile.write(page)
        if mode == "503x2" and n <= 2: return head(503, Content_Length=0)
        if mode == "norange": start, r = 0, None
        if mode == "corrupt" or (mode == "corrupt1" and n == 1): data = data[:-1] + bytes([data[-1] ^ 1])
        if r and start >= len(data): return head(416, Content_Length=0)
        if r: head(206, Content_Length=len(data) - start, Content_Range=f"bytes {start}-{len(data)-1}/{len(data)}")
        else: head(200, Content_Length=len(data))
        end = len(data)
        if mode in ("drop", "norange") and what == "model": end = min(end, start + 2 * MB) if n < 4 else end
        try:
            for i in range(start, end, 65536):
                if mode == "stall" and n == 1 and i >= start + MB: time.sleep(6); break
                self.wfile.write(data[i:min(i + 65536, end)])
                if mode == "slow": time.sleep(0.02)
        except OSError: pass
        if end < len(data) or mode == "stall": self.close_connection = True

class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64
    def handle_error(self, *a): pass
srv = Server(("127.0.0.1", 0), H); PORT = srv.server_port
threading.Thread(target=srv.serve_forever, daemon=True).start()

class T:
    def __init__(s, name):
        s.name = name; s.base = ROOT / name; shutil.rmtree(s.base, ignore_errors=True); s.base.mkdir(parents=True)
        s.dir = s.base / "legendas"
    def items(s, mode, port=None, ids=("motor-1", "modelo-1"), unpacked=400_000, zipdata=None):
        u = f"http://127.0.0.1:{port or PORT}/{s.name}/{mode}/"
        (s.base / "itens.txt").write_text(f"{ids[0]}||{u}zip|{sha(ZIP) if zipdata is None else zipdata}|{len(ZIP)}|1|{unpacked}\n{ids[1]}|m.gguf|{u}model|{sha(MODEL)}|{len(MODEL)}|0|0\n")
    def cmd(s, *acts, stall=2, scale=0.02): return [str(EXE), str(s.dir.parent), str(s.base / "itens.txt"), str(stall), str(scale), *acts]
    def run(s, *acts, **k):
        s.out = subprocess.run(s.cmd(*acts, **k), capture_output=True, text=True, timeout=50, env=ENV).stdout.splitlines()
        return s.out[-1].split()[1:3]
    def requests(s, what="model"): return [r for w, r in log.get(s.name, []) if w == what]
    def intact(s, ids=("motor-1", "modelo-1")):
        assert (s.dir / ids[1] / "m.gguf").read_bytes() == MODEL
        assert (s.dir / ids[0] / "bin/motor.exe").exists() and (s.dir / ids[0] / "LICENSE").exists()
        assert sorted(p.name for p in s.dir.iterdir()) == sorted(ids), list(s.dir.iterdir())
    def part(s): return s.dir / "baixando/modelo-1.part"

def normal(t): t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact(); assert t.run() == ["Ready", "None"]
def redirecionamento(t): t.items("redir"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def redireciona_sem_fim(t): t.items("loop"); assert t.run("start", "wait") == ["NotInstalled", "WrongContent"]
def cai_e_continua(t):
    t.items("drop"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
    r = t.requests(); assert r[0] is None and all(r[1:]) and len(r) >= 3, r
    assert any(l.startswith("muda Waiting Interrupted") for l in t.out), t.out
def servidor_sem_continuacao(t): t.items("norange"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def trava_no_meio(t):
    t.items("stall"); a = time.time(); assert t.run("start", "wait", stall=1.5) == ["Ready", "None"]; assert time.time() - a < 25; t.intact()
def cancelar_e_continuar(t):
    t.items("slow"); assert t.run("start", f"until={2*MB}", "cancel", "wait") == ["Paused", "None"]
    have = t.part().stat().st_size; assert MB < have < len(MODEL)
    assert not (t.dir / "modelo-1").exists()
    n = len(t.requests()); t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
    assert t.requests()[n] == f"bytes={have}-", t.requests()
def app_morto_no_meio(t):
    t.items("slow"); p = subprocess.Popen(t.cmd("start", "wait"), stdout=subprocess.DEVNULL, env=ENV)
    while not (t.part().exists() and t.part().stat().st_size > MB): time.sleep(0.02)
    p.kill(); p.wait(); assert t.run() == ["Paused", "None"]
    n = len(t.requests()); t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact(); assert t.requests()[n]
def bloqueado(t):
    t.items("ok", port=1); assert t.run("start", "wait", scale=0.01) == ["NotInstalled", "NoConnection"]
    assert any(l.startswith("muda Waiting NoConnection") for l in t.out)
    t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def bloqueado_no_meio(t):
    t.items("slow"); t.run("start", f"until={2*MB}", "cancel", "wait"); have = t.part().stat().st_size
    t.items("ok", port=1); assert t.run("start", "wait", scale=0.01) == ["Paused", "NoConnection"]; assert t.part().stat().st_size == have
    t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def cancelar_na_espera(t):
    t.items("ok", port=1); a = time.time(); assert t.run("start", "ms=5000", "cancel", "wait", scale=20) == ["NotInstalled", "None"]; assert time.time() - a < 12
def corrompido_uma_vez(t): t.items("corrupt1"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def corrompido_sempre(t): t.items("corrupt"); assert t.run("start", "wait") == ["NotInstalled", "Corrupt"]; assert not (t.dir / "motor-1").exists()
def erro_404(t): t.items("404"); assert t.run("start", "wait") == ["NotInstalled", "Server"]; assert t.out[-1].split()[3] == "404"; assert len(t.requests("zip")) == 1
def erro_503_passageiro(t): t.items("503x2"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()
def pagina_de_login(t):
    t.items("slow"); t.run("start", f"until={2*MB}", "cancel", "wait"); have = t.part().stat().st_size
    t.items("login"); assert t.run("start", "wait") == ["Paused", "WrongContent"]; assert t.part().stat().st_size == have
def sem_espaco(t): t.items("ok", unpacked=10**15); assert t.run("start", "wait") == ["NotInstalled", "NoSpace"]; assert not log.get(t.name)
def zip_so_o_escolhido(t):
    t.items("ok"); f = t.base / "itens.txt"; a, b = f.read_text().splitlines(); n = zipfile.ZipFile(io.BytesIO(ZIP)).namelist(); one = next(x for x in n if not x.endswith("/"))
    f.write_text(f"{a}|{one}\n{b}\n"); assert t.run("start", "wait") == ["Ready", "None"]
    got = [p.relative_to(t.dir / "motor-1").as_posix() for p in (t.dir / "motor-1").rglob("*") if p.is_file()]; assert len(n) > 1 and got == [one], (n, got)
def zip_estragado(t):
    bad = b"isto nao e um zip" * 1000; f = t.base / "itens.txt"; t.items("ok"); d = t.dir / "baixando"; d.mkdir(parents=True); (d / "motor-1.part").write_bytes(bad)
    L = f.read_text().splitlines(); c = L[0].split("|"); c[3], c[4] = sha(bad), str(len(bad)); f.write_text("|".join(c) + "\n" + L[1] + "\n")
    assert t.run("start", "wait")[1] == "Extract"; assert not (t.dir / "motor-1").exists()
def versao_nova_baixa_so_o_que_mudou(t):
    t.items("ok"); t.run("start", "wait"); n = len(t.requests()); t.items("ok", ids=("motor-2", "modelo-1"))
    assert t.run() == ["Paused", "None"]; assert t.run("start", "wait") == ["Ready", "None"]; t.intact(("motor-2", "modelo-1")); assert len(t.requests()) == n
def instalado_estragado(t):
    t.items("ok"); t.run("start", "wait"); f = t.dir / "modelo-1/m.gguf"; f.write_bytes(bytes(len(MODEL))); n = len(t.requests())
    assert t.run("start", "wait") == ["Ready", "None"]; t.intact(); assert len(t.requests()) == n + 1
def instalado_certo_nao_baixa(t):
    t.items("ok"); t.run("start", "wait"); n = len(log[t.name]); assert t.run("start", "wait") == ["Ready", "None"]; assert len(log[t.name]) == n
    assert any(l.startswith("muda Verifying") or l.startswith("inicio Ready") for l in t.out)
def instalado_preso_nao_apaga(t):
    t.items("ok"); t.run("start", "wait"); f = t.dir / "modelo-1/m.gguf"
    import ctypes; k = ctypes.windll.kernel32; k.CreateFileW.restype = ctypes.c_void_p; h = k.CreateFileW(str(f), 0x80000000, 0, None, 3, 0, None)
    assert t.run("start", "wait")[1] == "Disk"; k.CloseHandle(ctypes.c_void_p(h)); t.intact()
def duas_janelas(t):
    t.items("slow"); p = subprocess.Popen(t.cmd("start", "wait"), stdout=subprocess.PIPE, text=True, env=ENV)
    while not t.part().exists(): time.sleep(0.02)
    assert t.run("start", "wait")[1] == "Busy"
    assert p.communicate(timeout=40)[0].splitlines()[-1].split()[1] == "Ready"; t.intact()
def acentos_na_pasta(t):
    t.dir = t.base / "Usuário José 漢" / "legendas"; t.items("ok"); assert t.run("start", "wait") == ["Ready", "None"]; t.intact()

shutil.rmtree(ROOT, ignore_errors=True); ROOT.mkdir(parents=True)
ENV = dict(os.environ, USERPROFILE=str(ROOT / "perfil"), LOCALAPPDATA=str(ROOT / "perfil/AppData/Local")); (ROOT / "perfil/AppData/Local").mkdir(parents=True)
tests = [f for f in list(globals().values()) if callable(f) and getattr(f, "__code__", None) and f.__code__.co_varnames[:1] == ("t",) and f.__code__.co_argcount == 1]
def go(f):
    t = T(f.__name__); a = time.time()
    try: f(t); return True, f"OK    {f.__name__} ({time.time()-a:.1f}s)"
    except BaseException as e: return False, f"FALHA {f.__name__}: {type(e).__name__} {e} | {getattr(t, 'out', '')[-6:]}"
with ThreadPoolExecutor(8) as ex: res = list(ex.map(go, tests))
print(*(m for _, m in res), sep="\n"); bad = sum(not ok for ok, _ in res)
print(f"{len(res)-bad} de {len(res)} passaram"); sys.exit(bad != 0)
