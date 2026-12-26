#!/usr/bin/env python3
"""A forged module for looking at main/setup.html in a browser, without a module. PC only; it serves the page and a made-up
/api/setup and /api/setup/scan. Run:  fake_module.py [PORT]   then open  http://127.0.0.1:PORT/?case=CASE
CASE (what the driver script, appended to the page, does after the list of networks is shown — the page itself is served unchanged):
  form      nothing: the empty form with the list of networks (no password, "Skip" chosen)
  open      Save with nothing filled in: no password, no home network -> the summary for an open module
  pass      one password, no home network -> the summary with DPOS-ESP-XXXX
  home      one password, a network picked from the list and its password -> the summary with the home network
  homeopen  no password, an open network picked -> the summary for an open module on a home network
  sep       "More options": separate passwords, a hidden network typed by hand -> the summary
  short     a password of 5 characters: refused by the page with the explanation about Wi-Fi
  badhome   a network picked, home password of 3 characters: refused by the page
  refused   the module answers 400 · busy 409 · again 409 "already set up" · fail 500 · lost (no answer to the POST)
  notsaved  the module saved the passwords but not the home network
  noinfo    GET /api/setup fails · nonets (empty list) · scanbusy (the module is busy) · scanlong (the search never ends)
The list of networks holds names that try to be markup, a long name and a name with quotes: they must show as plain text.
Add &open=1 to unfold "If it does not open" in the summary.
Login page: http://127.0.0.1:PORT/login and /login?case=wrong.
Headless look, phone width:
  google-chrome --headless=new --window-size=390,1500 --virtual-time-budget=9000 --screenshot=o.png 'http://127.0.0.1:PORT/?case=home'
"""
import http.server, json, os, sys, urllib.parse
LOGIN = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'main', 'login.html'), encoding='utf-8').read()
PAGE = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'main', 'setup.html'), encoding='utf-8').read()
DRIVER = '''<script>
(async()=>{const c=new URLSearchParams(location.search).get('case');if(!c||['form','noinfo','nonets','scanbusy','scanlong'].includes(c))return;
 const $=id=>document.getElementById(id),wait=ms=>new Promise(r=>setTimeout(r,ms));
 for(let i=0;i<40&&$('rf').disabled;i++)await wait(200);
 await wait(200);
 const pick=t=>{for(const b of document.querySelectorAll('#nets button'))if(b.querySelector('.nm').textContent.startsWith(t)){b.click();return}};
 const set=(id,v)=>{$(id).value=v;$(id).dispatchEvent(new Event('input'))};
 if(c==='pass'||c==='home'||c==='notsaved'||['refused','busy','again','fail','lost'].includes(c))set('pw','my-module-pass');
 if(c==='short')set('pw','abc12');
 if(c==='home'||c==='notsaved'){pick('HomeNet');set('wp','home-wifi-password')}
 if(c==='homeopen')pick('Cafe Guest');
 if(c==='badhome'){pick('HomeNet');set('wp','abc')}
 if(c==='sep'){$('more').open=true;$('sep').click();set('ap','wifi pass 123');set('ad','login7');pick('Other network');set('ss','MyHiddenNet');set('wp','hidden-net-pass')}
 $('go').click();
 if(new URLSearchParams(location.search).get('open')){for(let i=0;i<40&&$('done').hidden;i++)await wait(200);$('fail').open=true}})();
</script>'''
LOGIN_DRIVER = '''<script>
(async()=>{if(new URLSearchParams(location.search).get('case')!=='wrong')return;
 await new Promise(r=>setTimeout(r,300));document.getElementById('pw').value='not-the-password';document.getElementById('go').click();})();
</script>'''
REPLY = {'refused': (400, 'password has a character that is not allowed'),
         'busy': (409, 'busy: FPGA load from the instrument (no flash writes now)'),
         'again': (409, 'not allowed: this module is already set up or its storage cannot be read; restart the module'),
         'fail': (500, 'nvs write failed')}
NETS = [{'ssid': 'HomeNet', 'rssi': -48, 'lock': True}, {'ssid': 'Cafe Guest', 'rssi': -63, 'lock': False},
        {'ssid': '<img src=x onerror=alert(1)>', 'rssi': -66, 'lock': True}, {'ssid': 'Net "quoted" \\ name', 'rssi': -71, 'lock': True},
        {'ssid': 'A-very-long-network-name-of-32-b', 'rssi': -80, 'lock': True}, {'ssid': 'caf\u00e9 \U0001F600', 'rssi': -88, 'lock': False}]


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, body, ct='text/plain'):
        b = body.encode()
        self.send_response(code)
        self.send_header('Content-Type', ct)
        self.send_header('Content-Length', str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def case(self):
        return urllib.parse.parse_qs(urllib.parse.urlparse(self.headers.get('Referer', '')).query).get('case', [''])[0]

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        c = self.case()
        if path == '/':
            self.send(200, PAGE.replace('</main></body></html>', DRIVER + '</main></body></html>'), 'text/html; charset=utf-8')
        elif path == '/login':          # the login page of a set-up module; ?case=wrong types a password and gets 401
            self.send(200, LOGIN.replace('</main></body></html>', LOGIN_DRIVER + '</main></body></html>'), 'text/html; charset=utf-8')
        elif path == '/api/setup' and c != 'noinfo':
            self.send(200, json.dumps({'state': 'never_set_up', 'version': '0.16.0', 'ap': 'DPOS-SETUP-3F9A', 'ap_auth': 'wpa2_wpa3',
                                       'ap_after': 'DPOS-ESP-3F9A', 'host': 'dpos-esp-3f9a.local'}), 'application/json')
        elif path == '/api/setup/scan' and c != 'noinfo':
            st = 'busy' if c == 'scanbusy' else 'scanning' if c == 'scanlong' else 'done'
            nets = [] if c in ('nonets', 'scanbusy', 'scanlong') else NETS
            self.send(200, json.dumps({'state': st, 'age_s': 0, 'hidden': 1 if nets else 0, 'odd': 0, 'nets': nets}), 'application/json')
        else:
            self.send(404, '')

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        if urllib.parse.urlparse(self.path).path == '/api/login':
            self.send(401, '{"result":"wrong"}', 'application/json')
            return
        c = self.case()
        if c == 'lost':
            self.connection.close()
        elif c in REPLY:
            self.send(*REPLY[c])
        else:
            try:
                o = json.loads(body)
            except ValueError:
                o = {}
            if not isinstance(o.get('admin_pass'), str) or not isinstance(o.get('ap_pass'), str):
                self.send(400, 'need {"admin_pass", "ap_pass"}')
                return
            home = 'none' if 'ssid' not in o else 'not_saved' if c == 'notsaved' else 'saved'
            self.send(200, json.dumps({'result': 'saved', 'home': home, 'ap': 'DPOS-ESP-3F9A', 'ap_open': o['ap_pass'] == '',
                                       'login': o['admin_pass'] != '', 'host': 'dpos-esp-3f9a.local', 'ap_ip': '192.168.4.1'}), 'application/json')


http.server.ThreadingHTTPServer(('127.0.0.1', int(sys.argv[1]) if len(sys.argv) > 1 else 18765), H).serve_forever()
