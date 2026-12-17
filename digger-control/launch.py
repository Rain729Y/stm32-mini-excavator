from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import subprocess
import webbrowser


def open_controller(url):
    browsers = (
        ("ProgramFiles", "Google/Chrome/Application/chrome.exe"),
        ("ProgramFiles(x86)", "Microsoft/Edge/Application/msedge.exe"),
        ("ProgramFiles", "Microsoft/Edge/Application/msedge.exe"),
    )
    for folder, executable in browsers:
        browser = Path(os.environ.get(folder, "C:/Program Files")) / executable
        if browser.is_file():
            subprocess.Popen([str(browser), url])
            return
    webbrowser.open(url)


if __name__ == "__main__":
    handler = partial(SimpleHTTPRequestHandler, directory=str(Path(__file__).resolve().parent))
    try:
        server = ThreadingHTTPServer(("127.0.0.1", 8765), handler)
    except OSError:
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)

    with server:
        address = f"http://127.0.0.1:{server.server_port}/"
        print(address, flush=True)
        open_controller(address)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
