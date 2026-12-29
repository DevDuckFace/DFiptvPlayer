"""Testa o instalador de teste (cmake -DDFIPTV_SETUP_TEST=ON) sem internet e sem tocar na instalação real.
Uso: python run_setup_tests.py <setup de teste> <pasta com uma instalação, para copiar o VLC> <pasta temporária> [funcional|telas]
Cada teste tem perfil, chave de registro e mutex próprios. As janelas abrem numa área de trabalho separada, invisível."""
import ctypes, hashlib, io, json, os, re, shutil, subprocess, sys, threading, time, wave, winreg, zipfile
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

SETUP, VLC, ROOT = (Path(a).resolve() for a in sys.argv[1:4])
WHAT = sys.argv[4] if len(sys.argv) > 4 else "funcional"
u, k, gdi = ctypes.windll.user32, ctypes.windll.kernel32, ctypes.windll.gdi32
for f, r in ((u.GetDlgItem, w.HWND), (u.CreateDesktopW, w.HANDLE), (k.CreateMutexW, w.HANDLE), (u.GetWindowDC, w.HDC), (gdi.CreateCompatibleDC, w.HDC),
             (gdi.CreateCompatibleBitmap, w.HBITMAP), (gdi.SelectObject, w.HGDIOBJ)): f.restype = r
u.SetThreadDesktop.argtypes = [w.HANDLE]; u.SendMessageW.argtypes = [w.HWND, w.UINT, ctypes.c_void_p, ctypes.c_void_p]; u.PostMessageW.argtypes = u.SendMessageW.argtypes
u.GetDlgItem.argtypes = [w.HWND, ctypes.c_int]; u.PrintWindow.argtypes = [w.HWND, w.HDC, w.UINT]; k.CloseHandle.argtypes = [w.HANDLE]
gdi.CreateCompatibleDC.argtypes = [w.HDC]; gdi.CreateCompatibleBitmap.argtypes = [w.HDC, ctypes.c_int, ctypes.c_int]; gdi.SelectObject.argtypes = [w.HDC, w.HGDIOBJ]
u.EnumDesktopWindows.argtypes = [w.HANDLE, ctypes.c_void_p, w.LPARAM]
gdi.GetDIBits.argtypes = [w.HDC, w.HBITMAP, w.UINT, w.UINT, ctypes.c_void_p, ctypes.c_void_p, w.UINT]; gdi.DeleteObject.argtypes = [w.HGDIOBJ]; gdi.DeleteDC.argtypes = [w.HDC]
u.ReleaseDC.argtypes = [w.HWND, w.HDC]
DESK = u.CreateDesktopW("dfiptvtest", None, None, 0, 0x10000000, None); assert DESK

MB = 1 << 20
MODELS = {"asr": os.urandom(MB) * 6, "mt": os.urandom(MB) * 9}
_w = io.BytesIO()
with wave.open(_w, "wb") as f: f.setnchannels(1); f.setsampwidth(2); f.setframerate(16000); f.writeframes(bytes(16000 * 2 * 60))   # 1 min de silêncio
MODELS["som.wav"] = _w.getvalue()
class Zeros:   # o tamanho do pacote verdadeiro, sem ocupar memória: só para as telas
    def __len__(s): return 2143547289
    def __getitem__(s, x): return bytes(min(x.stop, len(s)) - x.start)
MODELS["grande"] = Zeros()
sha = lambda b: hashlib.sha256(b).hexdigest()
log, lock = [], threading.Lock()
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        _, test, mode, what = self.path.split("/"); data = MODELS.get(what, b""); r = self.headers.get("Range")
        with lock: log.append((test, what, r))
        if mode == "404": self.send_response(404); self.send_header("Content-Length", "0"); return self.end_headers()
        with lock: first = sum(x[:2] == (test, what) for x in log) == 1
        if mode == "mudo-antes" and first: return time.sleep(15)
        a = int(re.match(r"bytes=(\d+)-", r)[1]) if r else 0
        self.send_response(206 if r else 200); self.send_header("Content-Length", str(len(data) - a))
        if r: self.send_header("Content-Range", f"bytes {a}-{len(data)-1}/{len(data)}")
        self.end_headers()
        try:
            for i in range(a, len(data), 65536):
                if mode.startswith("mudo-") and (first or mode == "mudo-sempre") and i - a >= {"mudo-zero": 0}.get(mode, MB): time.sleep(15); return
                self.wfile.write(data[i:i + 65536])
                if mode == "slow": time.sleep(0.12 if what != "grande" else 0.008)
        except OSError: pass
class Server(ThreadingHTTPServer):
    daemon_threads = True; request_queue_size = 64
    def handle_error(self, *a): pass
srv = Server(("127.0.0.1", 0), H); PORT = srv.server_port
threading.Thread(target=srv.serve_forever, daemon=True).start()

TAP = "plugins/audio_filter/libdfiptv_tap_plugin.dll"
class SI(ctypes.Structure):
    _fields_ = [("cb", w.DWORD), ("r", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR), *[(f"x{i}", w.DWORD) for i in range(8)], ("show", w.WORD), ("cr2", w.WORD), ("r2", ctypes.c_void_p), ("i", w.HANDLE), ("o", w.HANDLE), ("e", w.HANDLE)]
class PI(ctypes.Structure): _fields_ = [("p", w.HANDLE), ("t", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]

class T:
    def __init__(s, name, app=None):
        s.name = name; s.base = ROOT / name; shutil.rmtree(s.base, ignore_errors=True)
        for d in ("Desktop", "AppData/Local/Temp", "AppData/Roaming/Microsoft/Windows/Start Menu/Programs"): (s.base / d).mkdir(parents=True)
        s.app = s.base / (app or "AppData/Local/Programs/DFiptvPlayer"); s.data = s.base / "AppData/Local/DFiptvPlayer"
        s.key = "Software\\DFiptvPlayer-teste-" + name; s.nokey()
        s.mutex = "DFiptvPlayerTeste-" + name; s.itemsfile = s.base / "itens.txt"
        s.env = dict(os.environ, USERPROFILE=str(s.base), LOCALAPPDATA=str(s.base / "AppData/Local"), APPDATA=str(s.base / "AppData/Roaming"), TEMP=str(s.base / "AppData/Local/Temp"),
                     TMP=str(s.base / "AppData/Local/Temp"), DFIPTV_TEST_KEY=s.key, DFIPTV_TEST_MUTEX=s.mutex, DFIPTV_TEST_ITEMS=str(s.itemsfile), DFIPTV_TEST_RETRY_SCALE="0.02")
        s.items()
    def nokey(s):
        try: winreg.DeleteKey(winreg.HKEY_CURRENT_USER, s.key)
        except OSError: pass
    def items(s, mode="ok", port=None, mt="mt-1", big=0):
        L = lambda i, f: f"{i}|{f}.gguf|http://127.0.0.1:{port or PORT}/{s.name}/{mode}/{f}|{sha(MODELS[f])}|{len(MODELS[f])}|0|{big}"
        s.itemsfile.write_text(L("asr-1", "asr") + "\n" + L(mt, "mt") + "\n")
    def vlc(s):   # o VLC já no lugar: nada é baixado da internet
        s.app.mkdir(parents=True, exist_ok=True)
        for f in ("libvlc.dll", "libvlccore.dll", "vlc-cache-gen.exe"): shutil.copy2(VLC / f, s.app)
        shutil.copytree(VLC / "plugins", s.app / "plugins", dirs_exist_ok=True); (s.app / "plugins/plugins.dat").unlink(missing_ok=True)
    def silent(s, *a, exe=None): return subprocess.run([str(exe or SETUP), "/S", *([] if exe else ["/D=" + str(s.app)]), *a], env=s.env, timeout=60).returncode
    def uninstall(s, *a):
        m = s.app / "uninstall.dat"   # o VLC copiado por vlc() entra na lista, como se o instalador o tivesse posto
        m.write_text("\n".join([m.read_text("utf8").rstrip("\n"), *(str(f.relative_to(s.app)) for f in s.app.rglob("*") if f.name.startswith(("libvlc", "vlc-")) or "plugins" in f.parts)]) + "\n", "utf8")
        c = s.silent("/uninstall", *a, exe=s.app / "uninstall.exe")
        for _ in range(60):
            if not s.app.exists(): break
            time.sleep(0.2)
        return c
    def reg(s, v):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, s.key) as h: return winreg.QueryValueEx(h, v)[0]
        except OSError: return None
    def pack(s, *ids): return all((s.app / "legendas" / i / f"{i[:-2]}.gguf").exists() and (s.app / "legendas" / i / f"{i[:-2]}.gguf").read_bytes() == MODELS[i[:-2]] for i in ids or ("asr-1", "mt-1"))
    def requests(s): return [x for x in log if x[0] == s.name]
    def error(s):
        f = s.base / "AppData/Local/DFiptvPlayer-setup-error.txt"; return f.read_text("utf8").strip() if f.exists() else ""
    def userdata(s, lang=None):
        s.data.mkdir(parents=True, exist_ok=True); (s.data / "playlists.json").write_text("[1]"); (s.data / "favorites.json").write_text("[2]")
        (s.data / "config.json").write_text(json.dumps({"configVersion": 2, "language": lang or "", "volume": 33})); return s.snap()
    def snap(s): return {str(f.relative_to(s.data)): f.read_bytes() for f in s.data.rglob("*") if f.is_file()}
    # --- janelas
    def open(s, *a, exe=None, **env):
        cmd = subprocess.list2cmdline([str(exe or SETUP), *a]); e = "".join(f"{x}={y}\0" for x, y in sorted({**s.env, **env}.items(), key=lambda z: z[0].upper())) + "\0"
        si = SI(cb=ctypes.sizeof(SI), desktop="WinSta0\\dfiptvtest"); pi = PI()
        assert k.CreateProcessW(None, ctypes.create_unicode_buffer(cmd), None, None, False, 0x400, ctypes.create_unicode_buffer(e), str(s.base), ctypes.byref(si), ctypes.byref(pi)), ctypes.GetLastError()
        s.pi = pi; return s
    def windows(s):
        out = []
        @ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
        def cb(h, _):
            p = w.DWORD(); u.GetWindowThreadProcessId(w.HWND(h), ctypes.byref(p))
            if p.value == s.pi.pid and u.IsWindowVisible(w.HWND(h)):
                c = ctypes.create_unicode_buffer(64); u.GetClassNameW(w.HWND(h), c, 64)
                if c.value in ("DFTSSetup", "#32770"): out.append((c.value, h))
            return True
        u.EnumDesktopWindows(DESK, cb, 0); return out
    def wait(s, cls, sec=15):
        end = time.time() + sec
        while time.time() < end:
            for c, h in s.windows():
                if c == cls: time.sleep(0.35); return h
            time.sleep(0.05)
        raise TimeoutError(f"{s.name}: janela {cls} não abriu")
    def gone(s, cls):
        while any(c == cls for c, _ in s.windows()): time.sleep(0.05)
    def text(s, h, i):
        b = ctypes.create_unicode_buffer(1024); u.SendMessageW(u.GetDlgItem(h, i), 13, 1024, ctypes.addressof(b)); return b.value
    def until(s, h, test, sec=60):
        end = time.time() + sec
        while time.time() < end:
            if test(s.text(h, 108)): return s.text(h, 108)
            time.sleep(0.03)
        raise TimeoutError(f"{s.name}: ficou em '{s.text(h, 108)}'")
    def click(s, h, i): u.PostMessageW(u.GetDlgItem(h, i), 0xF5, 0, 0)
    def dlgbutton(s, h, n): u.PostMessageW(h, 0x466, 1000 + n, 0)   # TDM_CLICK_BUTTON
    def lang(s, h, n): c = u.GetDlgItem(h, 111); u.SendMessageW(c, 0x14E, n, 0); u.SendMessageW(h, 0x111, 111 | 1 << 16, c)
    def end(s): r = k.WaitForSingleObject(w.HANDLE(s.pi.p), 15000); c = w.DWORD(); k.GetExitCodeProcess(w.HANDLE(s.pi.p), ctypes.byref(c)); return c.value if r == 0 else None
    def kill(s): k.TerminateProcess(w.HANDLE(s.pi.p), 9); k.WaitForSingleObject(w.HANDLE(s.pi.p), 5000)
    def shot(s, h, name):   # repete até sair igual duas vezes: a foto pode pegar um texto no meio do desenho
        f = ROOT / "img" / f"{name}.png"; last = None
        for _ in range(8):
            s.shot1(h, name); now = f.read_bytes()
            if now == last: return
            last = now; time.sleep(0.05)
    def shot1(s, h, name):
        from PIL import Image
        r = w.RECT(); u.GetWindowRect(w.HWND(h), ctypes.byref(r)); W, Hh = r.right - r.left, r.bottom - r.top
        dc = u.GetWindowDC(w.HWND(h)); m = gdi.CreateCompatibleDC(dc); b = gdi.CreateCompatibleBitmap(dc, W, Hh); gdi.SelectObject(m, b); u.PrintWindow(h, m, 2)
        hdr = (ctypes.c_int32 * 10)(40, W, -Hh, 1 | 32 << 16, 0, 0, 0, 0, 0, 0); px = ctypes.create_string_buffer(W * Hh * 4); gdi.GetDIBits(m, b, 0, Hh, px, hdr, 0)
        (ROOT / "img").mkdir(exist_ok=True); Image.frombuffer("RGB", (W, Hh), px, "raw", "BGRX", 0, 1).save(ROOT / "img" / f"{name}.png")
        gdi.DeleteDC(m); gdi.DeleteObject(b); u.ReleaseDC(w.HWND(h), dc)

# ---------------------------------------------------------------- funcional
def nova_com_legendas(t):
    t.vlc(); (t.app / "plugins/audio_filter/libdfiptv_tap_plugin.dll").unlink(missing_ok=True); assert t.silent("/SUBTITLES=yes") == 0; assert t.pack(); assert (t.app / TAP).stat().st_size > 1000; assert (t.app / "dfiptv-legenda.exe").read_bytes()[:2] == b"MZ"; assert b"libdfiptv_tap" in (t.app / "plugins/plugins.dat").read_bytes(); assert t.reg("DisplayVersion"); assert (t.app / "plugins/plugins.dat").exists()
    assert sorted(p.name for p in (t.app / "legendas").iterdir()) == ["asr-1", "mt-1"]
    assert not (t.data / "config.json").exists()      # idioma não escolhido: o app decide sozinho
    tmp = t.base / "AppData/Local/Temp/DFiptvPlayer"; (tmp / "thumbs").mkdir(parents=True); (tmp / "thumbs/a.jpg").write_bytes(b"x")   # miniaturas do app
    assert t.uninstall() == 0; assert not tmp.exists(); assert not t.app.exists(); assert not list(t.base.rglob("*.lnk")); assert t.reg("DisplayVersion") is None
def nova_sem_legendas(t): t.vlc(); assert t.silent("/SUBTITLES=no") == 0; assert not (t.app / "legendas").exists(); assert not t.requests()
def silencioso_sem_opcao_nao_baixa(t): t.vlc(); assert t.silent() == 0; assert not t.requests()
def legendas_falham_app_fica(t):
    t.vlc(); t.items(port=1); assert t.silent("/SUBTITLES=yes", "/LANG=pt") == 3; assert (t.app / "DFiptvPlayer.exe").exists() and t.reg("DisplayVersion"); assert "Sem conexão com 127.0.0.1" in t.error(), t.error()
    t.items(); assert t.silent("/SUBTITLES=yes") == 0; assert t.pack()
def vlc_sem_internet_nada_fica(t): t.env["DFIPTV_TEST_OFFLINE"] = "1"; assert t.silent("/LANG=ru") == 1; assert "Нет связи с download.videolan.org" in t.error(), t.error(); assert not t.app.exists()
def fechado_no_meio_continua(t):
    t.vlc(); t.items("slow"); p = subprocess.Popen([str(SETUP), "/S", "/D=" + str(t.app), "/SUBTITLES=yes"], env=t.env); part = t.app / "legendas/baixando/asr-1.part"
    while not (part.exists() and part.stat().st_size > MB): time.sleep(0.05)
    p.kill(); p.wait(); t.items(); n = len(t.requests()); assert t.silent() == 0; assert t.pack(); assert t.requests()[n][2], t.requests()   # silencioso retoma o que começou
def atualizar(t):
    t.vlc(); d = t.userdata("ru"); assert t.silent("/SUBTITLES=yes") == 0; n = len(t.requests()); assert t.silent() == 0; assert len(t.requests()) == n; assert t.pack(); assert t.snap() == d
    assert t.silent("/SUBTITLES=no") == 0; assert t.pack()                                     # desmarcar não apaga
    f = t.app / "legendas/mt-1/mt.gguf"; f.write_bytes(bytes(len(MODELS["mt"]))); assert t.silent() == 0; assert t.pack(); assert len(t.requests()) == n + 1   # estragado: só ele
    t.items(mt="mt-2"); assert t.silent() == 0; assert len(t.requests()) == n + 2; assert t.pack("asr-1", "mt-2"); assert not (t.app / "legendas/mt-1").exists()   # versão nova: só o que mudou
    assert t.uninstall() == 0; assert not t.app.exists() and t.snap() == d
def desinstalar_com_arquivo_preso(t):   # um antivírus pode segurar o uninstall.exe por alguns segundos
    t.vlc(); assert t.silent() == 0; k.CreateFileW.restype = w.HANDLE; h = k.CreateFileW(str(t.app / "uninstall.exe"), 0x80000000, 1, None, 3, 0, None)
    threading.Timer(6, lambda: k.CloseHandle(h)).start(); assert t.uninstall() == 0; assert not t.app.exists(), list(t.app.iterdir())
def auxiliar_terminando(t):   # ao sair, o auxiliar ainda segura os arquivos por um instante
    t.vlc(); assert t.silent("/SUBTITLES=yes") == 0; k.CreateFileW.restype = w.HANDLE; hold = lambda f, share, sec: threading.Timer(sec, lambda h=k.CreateFileW(str(f), 0x80000000, share, None, 3, 0, None): k.CloseHandle(w.HANDLE(h))).start()
    exe = t.app / "dfiptv-legenda.exe"; exe.write_bytes(b"velho"); hold(exe, 1, 3); assert t.silent() == 0; assert exe.read_bytes()[:2] == b"MZ"
    hold(exe, 1, 3); hold(t.app / "legendas/asr-1/asr.gguf", 1, 6); assert t.uninstall() == 0; assert not t.app.exists(), list(t.app.rglob("*"))
def auxiliar_aberto(t):   # o da pasta do app fecha; outro com o mesmo nome, em outro lugar, não
    t.vlc(); assert t.silent() == 0; ping = Path(os.environ["SystemRoot"]) / "System32/ping.exe"; other = t.base / "outro/dfiptv-legenda.exe"; mine = t.app / "dfiptv-legenda.exe"; other.parent.mkdir()
    shutil.copy2(ping, other); shutil.copy2(ping, mine); go_ = lambda x: subprocess.Popen([str(x), "127.0.0.1", "-n", "90"], stdout=subprocess.DEVNULL); o, a = go_(other), go_(mine)
    try:
        assert t.silent() == 0; assert a.poll() is not None, "atualizar não fechou"; assert mine.read_bytes() != ping.read_bytes(), "não trocou"; shutil.copy2(ping, mine); a = go_(mine)
        assert "dfiptv-legenda.exe" in (t.app / "uninstall.dat").read_text("utf8")
        assert t.uninstall() == 0; assert a.poll() is not None, "desinstalar não fechou"; assert not t.app.exists(); assert o.poll() is None, "fechou o de outra pasta"
    finally: o.kill(); a.kill(); o.wait(); a.wait()
def servidor_da_traducao(t):   # o llama-server das duas pastas do app fecha; o de outro lugar, não. As versões baixadas saem; as escolhas ficam
    t.vlc(); assert t.silent("/SUBTITLES=yes") == 0; ping = Path(os.environ["SystemRoot"]) / "System32/ping.exe"; antes = t.userdata(); (t.data / "legenda.json").write_text("{}"); antes["legenda.json"] = b"{}"
    lugares = [t.app / "legendas/llama-velho", t.data / "llama/b99999", t.base / "outro/llama/b1"]; ps = []
    def abre(d): d.mkdir(parents=True, exist_ok=True); shutil.copy2(ping, d / "llama-server.exe"); ps.append(subprocess.Popen([str(d / "llama-server.exe"), "127.0.0.1", "-n", "90"], stdout=subprocess.DEVNULL)); return ps[-1]
    try:
        a, b, outro = map(abre, lugares); assert t.silent("/SUBTITLES=yes") == 0; assert a.poll() is not None and b.poll() is not None, "atualizar não fechou"
        assert not lugares[0].exists(), "a versão antiga ficou"; assert lugares[1].exists(), "atualizar apagou a versão baixada"; b = abre(lugares[1])
        assert t.uninstall() == 0; assert b.poll() is not None, "desinstalar não fechou"; assert not t.app.exists(); assert not (t.data / "llama").exists(); assert t.snap() == antes, t.snap(); assert outro.poll() is None, "fechou o de outra pasta"
    finally: [(p.kill(), p.wait()) for p in ps]
def tinyasr_ao_lado(t):   # o .zip opcional ao lado do instalador só entra se for o esperado; sem ele, ou errado, nada muda e nada é dito
    t.vlc(); d = t.base / "baixados"; d.mkdir(); s = d / "setup.exe"; shutil.copy2(SETUP, s); z = d / "dfiptv-tinyasr-1.zip"; c = t.app / "tinyasr/dfiptv-tinyasr-1.zip"
    bom = os.urandom(200_000); espera = lambda b: t.env.__setitem__("DFIPTV_TEST_TINY", f"{sha(b)}|{len(b)}"); espera(bom)
    def instala(): r = subprocess.run([str(s), "/S", "/D=" + str(t.app)], env=t.env, timeout=60).returncode; assert r == 0 and not t.error(), (r, t.error()); assert not list(t.app.rglob("*.part")); return c.read_bytes() if c.exists() else None
    assert instala() is None and not c.parent.exists(), "sem o arquivo"
    for ruim in (bom[:-1] + bytes([bom[-1] ^ 1]), bom[:-1], bom + b"x", b""): z.write_bytes(ruim); assert instala() is None and not c.parent.exists(), len(ruim)
    z.write_bytes(bom); assert instala() == bom, "o certo não entrou"; z.write_bytes(b"outro"); assert instala() == bom, "perdeu o que já tinha"; z.unlink(); assert instala() == bom
    novo = os.urandom(99_999); espera(novo); assert instala() is None, "ficou o de outra versão"; z.write_bytes(novo); assert instala() == novo
    assert t.uninstall() == 0; assert not t.app.exists(); assert z.read_bytes() == novo, "mexeu no arquivo da pessoa"
def tinyasr_baixado(t):   # o que foi baixado no app: atualizar mantém, desinstalar apaga; o programa fecha só na pasta do app
    t.vlc(); assert t.silent() == 0; ping = Path(os.environ["SystemRoot"]) / "System32/ping.exe"; antes = t.userdata(); (t.data / "legenda.json").write_text("{}"); antes["legenda.json"] = b"{}"
    casa = t.data / "tinyasr"; (casa / "modelos").mkdir(parents=True); (casa / "modelos/en-es-it-pt.tzf").write_bytes(b"m" * 9999); ps = []
    def abre(d): d.mkdir(parents=True, exist_ok=True); shutil.copy2(ping, d / "dfiptv-tinyasr.exe"); ps.append(subprocess.Popen([str(d / "dfiptv-tinyasr.exe"), "127.0.0.1", "-n", "90"], stdout=subprocess.DEVNULL)); return ps[-1]
    try:
        a, outro = abre(casa / "1"), abre(t.base / "outro/tinyasr/1"); assert t.silent() == 0; assert a.poll() is not None, "atualizar não fechou"; assert (casa / "1/dfiptv-tinyasr.exe").exists() and (casa / "modelos/en-es-it-pt.tzf").stat().st_size == 9999, "atualizar apagou"
        a = abre(casa / "1"); assert t.uninstall() == 0; assert a.poll() is not None, "desinstalar não fechou"; assert not t.app.exists() and not casa.exists(); assert t.snap() == antes, t.snap(); assert outro.poll() is None, "fechou o de outra pasta"
    finally: [(p.kill(), p.wait()) for p in ps]
def assistir(t, stop, sec=60):   # abre em inglês, instala e devolve cada texto mostrado, com a hora
    t.open("/LANG=en"); h = t.wait("DFTSSetup", 30); u.SendMessageW(u.GetDlgItem(h, 101), 12, 0, ctypes.create_unicode_buffer(str(t.app))); u.SendMessageW(u.GetDlgItem(h, 105), 0xF1, 0, 0); t.click(h, 106); seen = []; end = time.time() + sec
    while time.time() < end:
        x = t.text(h, 108).replace("\xa0", " ")
        if x and (not seen or seen[-1][1] != x): seen.append((time.time(), x))
        if x and stop(x): return h, seen
        time.sleep(0.02)
    raise TimeoutError(f"parou em {seen[-5:]}")
def parado(t, mode):   # os dados param com a conexão aberta: avisa, tenta de novo e termina
    t.env["DFIPTV_TEST_RETRY_SCALE"] = "1"; t.vlc(); t.items(mode); h, seen = assistir(t, lambda x: x.startswith("DF IPTV Player is installed")); texts = [x for _, x in seen]
    assert texts[-1] == "DF IPTV Player is installed.", texts[-3:]; assert t.pack(); quiet = [i for i, x in enumerate(texts) if x.startswith("No data received for")]; assert quiet, texts
    down = [i for i, x in enumerate(texts) if x.startswith("Downloading the subtitles")]; assert seen[quiet[0]][0] - seen[max([i for i in down if i < quiet[0]], default=quiet[0])][0] < 4, seen   # avisa logo
    assert any(i > quiet[0] and "Next try in" in x and not x.startswith("No data") for i, x in enumerate(texts)), texts[-25:]; t.click(h, 106); assert t.end() == 0
def parado_antes_da_resposta(t): parado(t, "mudo-antes")
def parado_em_zero(t): parado(t, "mudo-zero")
def parado_no_meio(t): parado(t, "mudo-meio"); assert t.requests()[1][2], t.requests()   # continuou, não recomeçou
def parado_cancelar_responde(t):
    t.vlc(); t.items("mudo-sempre"); h, _ = assistir(t, lambda x: x.startswith("No data")); u.PostMessageW(h, 0x10, 0, 0); d = t.wait("#32770"); t.dlgbutton(d, 0); a = time.time(); t.until(h, lambda x: "was stopped" in x); assert time.time() - a < 2.5; t.click(h, 106); assert t.end() == 3
def vlc_parado(t):   # o mesmo no download do VLC
    MODELS["vlc-mudo"] = bytes(2 * MB); t.env["DFIPTV_TEST_VLC_URL"] = f"{PORT}/{t.name}/mudo-sempre/vlc-mudo"
    h, seen = assistir(t, lambda x: x.startswith("Trying the download again")); texts = [x for _, x in seen]; assert any(x.startswith("No data received for") for x in texts), texts
    t.until(h, lambda x: x.startswith("No data")); u.PostMessageW(h, 0x10, 0, 0); d = t.wait("#32770"); t.dlgbutton(d, 0); a = time.time(); t.until(h, lambda x: "cancelled" in x); assert time.time() - a < 2.5; assert not t.app.exists(); t.kill()
def pasta_chinesa(t): pasta(t)
def pasta_russa(t): pasta(t)
def pasta(t):
    t.app = t.base / ("程序 播放器" if t.name == "pasta_chinesa" else "Программы и игры") / "DFiptvPlayer"; t.vlc(); assert t.silent("/SUBTITLES=yes") == 0; assert t.pack(); assert (t.app / "plugins/plugins.dat").stat().st_size > 1000
    assert t.reg("InstallLocation") == str(t.app); d = t.base / "dados"; d.mkdir(); m3u = t.base / "lista.m3u"; m3u.write_text(f"#EXTM3U\n#EXTINF:-1,Um\nhttp://127.0.0.1:{PORT}/{t.name}/ok/som.wav\n")
    p = subprocess.Popen([str(t.app / "DFiptvPlayer.exe"), "--data-dir", str(d), "--test-window", "900x600", "--add-playlist", str(m3u), "--test-open-n", "1"], env=t.env, cwd=t.app); L = ""; end = time.time() + 30
    while "libVLC playing" not in L and time.time() < end:
        time.sleep(0.3); f = t.data / "dfiptv.log"; L = f.read_text("utf8", "replace") if f.exists() else ""
    time.sleep(3); L = f.read_text("utf8", "replace"); alive = p.poll() is None; p.kill(); p.wait(); assert alive and "libVLC playing" in L and "plugin ausente" not in L and "[ERR]" not in L, L[-900:]; assert any(x[1] == "som.wav" for x in t.requests()); (ROOT / f"{t.name}.log").write_text(L, "utf8")
    assert t.uninstall() == 0; assert not t.app.exists()
def vlc_extraido_com_temp_chines(t):
    z = t.base / "vlc.zip"; v = re.search(r"DFIPTV_VLC_VERSION[^0-9]*([\d.]+)", (Path(__file__).parents[2] / "CMakeLists.txt").read_text("utf8"))
    with zipfile.ZipFile(z, "w") as o:
        for f in VLC.rglob("*"):
            r = f.relative_to(VLC)
            if f.is_file() and (r.parts[0] == "plugins" or f.name.startswith(("libvlc", "vlc-"))) and f.name != "plugins.dat": o.write(f, f"vlc-{v[1]}/{r.as_posix()}")
    tmp = t.base / "临时 漢"; tmp.mkdir(); t.env.update(DFIPTV_TEST_VLC_ZIP=str(z), TEMP=str(tmp), TMP=str(tmp)); assert t.silent() == 0; assert (t.app / "libvlc.dll").exists() and (t.app / "plugins/plugins.dat").exists()
    assert not list(tmp.iterdir()); L = (t.app / "uninstall.dat").read_text("utf8"); assert "libvlc.dll" in L
    (t.app / "libvlc.dll").unlink(); assert t.silent() == 0; assert (t.app / TAP).exists()   # reparo: o VLC é posto de novo e o nosso plugin fica
    subprocess.run([str(t.app / "uninstall.exe"), "/S"], env=t.env); end = time.time() + 15
    while t.app.exists() and time.time() < end: time.sleep(0.2)
    assert not t.app.exists()
def idioma_escolhido_vai_para_o_app(t): t.vlc(); assert t.silent("/LANG=zh") == 0; assert json.loads((t.data / "config.json").read_text()) == {"configVersion": 2, "language": "zh"}; assert t.reg("SetupLanguage") == "zh"
def idioma_de_quem_ja_usa_fica(t): t.vlc(); d = t.userdata("fr"); assert t.silent("/LANG=zh") == 0; assert t.snap() == d
def idioma_do_app_manda(t): t.vlc(); t.userdata("ru"); assert t.silent() == 0; assert t.reg("SetupLanguage") == "ru"
def desinstalador_no_idioma_da_instalacao(t):
    t.vlc(); assert t.silent("/LANG=ru") == 0; (t.data / "config.json").write_text('{"language": "en"}')
    t.open("/uninstall", exe=t.app / "uninstall.exe"); h = t.wait("#32770"); b = ctypes.create_unicode_buffer(99); u.SendMessageW(h, 13, 99, ctypes.addressof(b)); t.dlgbutton(h, 1); assert t.end() == 1; assert b.value == "Удаление DF IPTV Player", b.value
def janela_escolhe_idioma_e_instala(t):
    t.vlc(); t.open("/D=x"); h = t.wait("DFTSSetup"); assert t.text(h, 101).endswith("DFiptvPlayer"); u.SendMessageW(u.GetDlgItem(h, 101), 12, 0, ctypes.create_unicode_buffer(str(t.app)))
    u.SendMessageW(u.GetDlgItem(h, 105), 0xF1, 0, 0); t.lang(h, 2); assert t.text(h, 106) == "安装", t.text(h, 106); t.click(h, 106); t.until(h, lambda x: x == "DF IPTV Player 已安装。"); t.click(h, 106); assert t.end() == 0
    assert t.pack(); assert json.loads((t.data / "config.json").read_text())["language"] == "zh"

# ---------------------------------------------------------------- telas
LANGS = ("pt", "en", "zh", "ru")
def screens(job):
    code, part = job
    u.SetThreadDesktop(DESK); n = LANGS.index(code); a = "/LANG=" + code; done = []
    def start(name, *args, **env):
        t = T(f"{code}-{name}"); t.vlc(); done.append(t); big = env.pop("big", 0); mode = env.pop("mode", "ok"); port = env.pop("port", None); t.items(mode, big=big)
        if not big: t.itemsfile.write_text(f"voz-1|a|http://127.0.0.1:{port or PORT}/{t.name}/{mode}/grande|{'0' * 64}|{len(MODELS['grande'])}|0|0\n")
        for key, v in env.pop("env", {}).items(): t.env[key] = v
        t.open(a, *args); h = t.wait("DFTSSetup"); u.SendMessageW(u.GetDlgItem(h, 101), 12, 0, ctypes.create_unicode_buffer(str(t.app))); u.SendMessageW(u.GetDlgItem(h, 105), 0xF1, 0, 0); return t, h
    try:
        if part == 0:
            for scale in (100, 125, 150):
                t, h = start(f"inicio{scale}", f"/SCALE={scale}"); t.shot(h, f"{code}-1-inicio-{scale}"); t.kill()
            t, h = start("espaco", big=10**15); t.click(h, 106); t.shot(t.wait("#32770"), f"{code}-2-sem-espaco"); t.kill()
            t, h = start("aberto"); m = k.CreateMutexW(None, False, t.mutex); t.click(h, 106); t.shot(t.wait("#32770"), f"{code}-3-app-aberto"); t.kill(); k.CloseHandle(m)
            for scale in (100, 150):
                t, h = start(f"bloqueio{scale}", f"/SCALE={scale}", port=1, env={"DFIPTV_TEST_RETRY_SCALE": "3" if scale == 100 else "0.01"}); t.click(h, 106)
                if scale == 100: t.until(h, lambda x: "127.0.0.1" in x); time.sleep(0.3); t.shot(h, f"{code}-A-legendas-bloqueadas"); t.kill(); t, h = start("mudo", mode="mudo-zero"); t.click(h, 106); t.until(h, lambda x: any(m in x for m in ("Sem receber", "No data", "没有收到", "не поступают"))); time.sleep(0.2); t.shot(h, f"{code}-F-sem-dados"); t.kill()
                else: t.until(h, lambda x: "127.0.0.1" in x and "DF" in x, 40); time.sleep(0.5); t.shot(h, f"{code}-B-sem-legendas-erro-150"); t.kill()
            t, h = start("vlc", env={"DFIPTV_TEST_OFFLINE": "1"}); (t.app / "libvlc.dll").unlink(); t.click(h, 106); time.sleep(1); u.PostMessageW(h, 0x10, 0, 0); d = t.wait("#32770"); t.shot(d, f"{code}-C-cancelar"); t.dlgbutton(d, 1)
            t.until(h, lambda x: "videolan" in x); time.sleep(0.4); t.shot(h, f"{code}-D-vlc-sem-internet"); t.click(h, 106); time.sleep(1); u.PostMessageW(h, 0x10, 0, 0); d = t.wait("#32770"); t.dlgbutton(d, 0); t.gone("#32770"); t.until(h, lambda x: x and "videolan" not in x); time.sleep(0.4); t.shot(h, f"{code}-E-cancelado"); assert not t.app.exists() or not (t.app / "DFiptvPlayer.exe").exists(); t.kill()
        else:
            t, h = start("baixa", mode="slow", env={"DFIPTV_TEST_RETRY_SCALE": "1"}); t.click(h, 106); t.until(h, lambda x: "/" in x and "(" in x or "（" in x); t.shot(h, f"{code}-4-baixando")
            u.PostMessageW(h, 0x10, 0, 0); d = t.wait("#32770"); t.shot(d, f"{code}-5-parar-legendas"); t.dlgbutton(d, 0); t.gone("#32770"); t.until(h, lambda x: "/s" not in x and "/秒" not in x and "/с" not in x); time.sleep(0.4); t.shot(h, f"{code}-6-sem-legendas-parado"); assert (t.app / "DFiptvPlayer.exe").exists()
            t.items(); t.click(h, 107); time.sleep(0.2); t.until(h, lambda x: x and len(x) < 40 and "DF" in x); time.sleep(1); t.shot(h, f"{code}-7-concluido"); t.click(h, 106); t.end()
            t.open(a); h = t.wait("DFTSSetup"); t.shot(h, f"{code}-8-atualizar"); t.kill()
            for _ in (0,):
                t.open("/uninstall", a, exe=t.app / "uninstall.exe"); d = t.wait("#32770"); t.shot(d, f"{code}-9-desinstalar-1"); t.dlgbutton(d, 0); time.sleep(0.8)
                d = t.wait("#32770"); t.shot(d, f"{code}-9-desinstalar-2"); t.dlgbutton(d, 1); time.sleep(0.8); d = t.wait("#32770"); t.shot(d, f"{code}-9-desinstalar-3"); t.dlgbutton(d, 0); assert t.end() == 0
        return True, f"OK    telas {code} {part}"
    except BaseException as e: return False, f"FALHA telas {code} {part}: {type(e).__name__} {e}"
    finally:
        for t in done:
            try: t.kill()
            except Exception: pass
            t.nokey(); shutil.rmtree(t.base, ignore_errors=True)

def go(f):
    u.SetThreadDesktop(DESK); t = T(f.__name__); a = time.time()
    try: f(t); r = True, f"OK    {f.__name__} ({time.time()-a:.1f}s)"
    except BaseException as e: r = False, f"FALHA {f.__name__} linha {e.__traceback__.tb_next.tb_lineno if e.__traceback__.tb_next else '?'}: {type(e).__name__} {str(e)[:300]} | {t.error()}"
    if hasattr(t, "pi"): t.kill()   # uma falha nao deixa janela aberta
    if r[0] or not os.environ.get("GUARDAR"): t.nokey(); shutil.rmtree(t.base, ignore_errors=True)
    return r
ROOT.mkdir(parents=True, exist_ok=True)
if WHAT == "telas":
    from concurrent.futures import ThreadPoolExecutor as X
    with X(5) as ex: res = list(ex.map(screens, [(l, p) for p in (0, 1) for l in sys.argv[5:] or LANGS]))
else:
    ONLY = sys.argv[5:]
    names = [n for n, f in list(globals().items()) if callable(f) and getattr(f, "__code__", None) and f.__module__ == "__main__" and f.__code__.co_varnames[:1] == ("t",) and f.__code__.co_argcount == 1 and n not in ("pasta", "assistir", "parado") and (not ONLY or n in ONLY)]
    with ThreadPoolExecutor(5) as ex: res = list(ex.map(lambda n: go(globals()[n]), names))
print(*(m for _, m in res), sep="\n"); bad = sum(not o for o, _ in res); print(f"{len(res)-bad} de {len(res)} passaram", flush=True); os._exit(bad != 0)
