// Start a single Proxima VM and a disposable Google Chrome renderer.
// Each loopback listener closes when QEMU makes its startup connection.
'use strict';
const {spawn} = require('node:child_process');
const net = require('node:net');
const path = require('node:path');
const fs = require('node:fs');
const {chromium} = require('playwright-core');
const cmd = path.join(process.env.ProgramFiles, 'qemu', 'qemu-system-x86_64.exe');
const disk = 'proxima-internet.img';
const temporary = process.argv.includes('--snapshot');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const HOST = '127.0.0.1';
const dns = require('node:dns').promises;
const denied = new net.BlockList();
for (const [ip,bits] of [['0.0.0.0',8],['127.0.0.0',8],['10.0.0.0',8],['100.64.0.0',10],
    ['169.254.0.0',16],['172.16.0.0',12],['192.168.0.0',16],['224.0.0.0',3]]) denied.addSubnet(ip,bits);
for (const [ip,bits] of [['::',128],['::1',128],['fc00::',7],['fe80::',10],['ff00::',8]]) denied.addSubnet(ip,bits,'ipv6');
async function publicWeb(address) {
    const u = new URL(address);
    if (!['http:', 'https:'].includes(u.protocol) || u.username || u.password || u.port) return false;
    const h = u.hostname.replace(/^\[|\]$/g,'');
    if (!h.includes('.') && !h.includes(':')) return false;
    const records = await dns.lookup(h, {all:true});
    return records.length > 0 && records.every(r => !denied.check(r.address, r.family===6 ? 'ipv6':'ipv4'));
}
function destination(input) {
    const t = input.trim();
    if (!t) throw Error('address');
    if (/^[a-z][a-z\d+.-]*:/i.test(t)) return new URL(t).href;
    return /^([^\s/]+\.)+[^\s/]+(\/\S*)?$/.test(t)
        ? new URL('https://' + t).href : 'https://www.google.com/search?q=' + encodeURIComponent(t);
}
let browser, page, context, vm, channel, stopping = false;
async function closePage() {
    const old = context;
    context = page = null;
    if (old) await old.close().catch(()=>{});
}
async function ensurePage(width, height) {
    if (!browser?.isConnected()) {
        // The branded stable channel uses the host's installed Chrome. launch()
        // creates a temporary user directory, and each guest session gets a new
        // incognito context. Never connect to a user's existing profile.
        browser = await chromium.launch({channel:'chrome', headless:true, chromiumSandbox:true,
            timeout:10000, args:['--disable-notifications','--disable-background-networking']});
        if (stopping) { await browser.close(); throw Error('closed'); }
    }
    if (!page || page.isClosed()) {
        await closePage();
        context = await browser.newContext({viewport:{width,height}, acceptDownloads:false,
            serviceWorkers:'block', permissions:[], reducedMotion:'reduce', locale:'ko-KR'});
        await context.route('**/*', async route => {
            try {
                if (await publicWeb(route.request().url())) return await route.continue();
            } catch {}
            await route.abort().catch(()=>{});
        });
        await context.routeWebSocket('**/*', async route => {
            try {
                if (await publicWeb(route.url().replace(/^ws/,'http'))) { route.connectToServer(); return; }
            } catch {}
            await route.close().catch(()=>{});
        });
        page = await context.newPage();
        page.setDefaultTimeout(7000);
        page.on('dialog', d=>d.dismiss().catch(()=>{}));
        page.on('filechooser', f=>f.setFiles([]).catch(()=>{}));
        page.on('download', f=>f.cancel().catch(()=>{}));
        context.on('page', p=>{ if (p!==page) p.close().catch(()=>{}); });
        // Keep ordinary links that would open another tab in the same viewport.
        await page.addInitScript(()=>{
            document.addEventListener('click', e=>{
                const a = e.target.closest?.('a[target]');
                if (a && a.target.toLowerCase()==='_blank') a.target='_self';
            },true);
        });
    }
    if (page.viewportSize().width!==width || page.viewportSize().height!==height)
        await page.setViewportSize({width,height});
}
function packet(code, label='', bytes=Buffer.alloc(0)) {
    const url = Buffer.from(label,'ascii').subarray(0,2047);
    const hdr = Buffer.alloc(16);
    hdr.write('PXR1'); hdr.writeUInt32LE(code,4);
    hdr.writeUInt32LE(url.length,8); hdr.writeUInt32LE(bytes.length,12);
    return Buffer.concat([hdr,url,bytes]);
}
async function render(req) {
    const op=req.readUInt32LE(4), width=req.readUInt32LE(8), height=req.readUInt32LE(12);
    const x=req.readInt32LE(16), y=req.readInt32LE(20), input=req.toString('ascii',28);
    if (op===8) { await closePage(); return packet(0); }
    if (width<160 || height<80 || width>1280 || height>800) return packet(3);
    try {
        await ensurePage(width,height);
        const nav={waitUntil:'domcontentloaded',timeout:9000};
        if (op===1) {
            const url=destination(input);
            if (!(await publicWeb(url))) return packet(2);
            await page.goto(url,nav);
        } else if (op===2) await page.goBack(nav);
        else if (op===3) await page.goForward(nav);
        else if (op===4) await page.reload(nav);
        else if (op===5 && x>=0 && y>=0 && x<width && y<height) await page.mouse.click(x,y);
        else if (op===6) {
            await page.mouse.move(width/2,height/2);
            await page.mouse.wheel(0, Math.min(height,Math.max(-height,y)));
        } else if (op===7) {
            for (const part of input.split(/([\n\b\t])/)) {
                if (!part) continue;
                const key={'\n':'Enter','\b':'Backspace','\t':'Tab'}[part];
                if (key) await page.keyboard.press(key);
                else await page.keyboard.insertText(part);
            }
        } else if (op!==0) return packet(3);
        if (op) await delay(op===6 ? 45 : 115);
        const url=page.url();
        if (!/^https?:\/\//.test(url)) return packet(2);
        const bytes=await page.screenshot({type:'jpeg', quality:86,timeout:3800,caret:'initial'});
        if (url!==page.url()) return packet(4);
        if (temporary) console.log('Rendered viewport',width,height,bytes.length);
        return packet(0,url,bytes);
    } catch (e) {
        if (temporary) console.error('Renderer error', e.name, e.message.split('\n')[0].slice(0,140));
        return packet(browser?.isConnected() ? 1 : 5);
    }
}
async function receive(socket) {
    let pending=Buffer.alloc(0);
    for await (const chunk of socket) {
        pending=Buffer.concat([pending,chunk]);
        while(pending.length>=28) {
            if (pending.toString('ascii',0,4)!=='PXW1' || pending.readUInt32LE(24)>2047) throw Error('Invalid request');
            const n=28+pending.readUInt32LE(24);
            if(pending.length<n) break;
            const answer=await render(pending.subarray(0,n));
            pending=pending.subarray(n);
            socket.write(answer);
        }
    }
}
const server=net.createServer(socket=>{
    if (channel) return socket.destroy();
    server.close();
    channel=socket;
    socket.setNoDelay(true);
    if (temporary) console.log('Renderer transport connected');
    receive(socket).catch(()=>socket.destroy()).finally(closePage);
});
const music = require('./music-share.cjs')(path.join(__dirname,'Music'),temporary);
const youtube = require('./youtube.cjs')(temporary);
async function stop(code) {
    if (stopping) return;
    stopping=true;
    if (server.listening) server.close();
    channel?.destroy();
    music.close();
    await youtube.close();
    await closePage();
    if (browser) await browser.close().catch(()=>{});
    process.exitCode=code;
}
if (!fs.existsSync(cmd) || !fs.existsSync(disk) || !fs.existsSync('ovmf.fd'))
    throw Error('Check the QEMU installation and the Proxima disk folder.');
async function start() {
    const musicPort=await music.listen();
    const youtubePort=await youtube.listen();
    const port=await new Promise((resolve,reject)=>{
        server.once('error',reject);
        server.listen(0,HOST,()=>resolve(server.address().port));
    });
    const args=['-name','Proxima-Desk-x64','-display',temporary?'none':'gtk,zoom-to-fit=off','-machine','q35','-accel',process.argv.includes('--tcg')?'tcg,thread=multi':'whpx,kernel-irqchip=off',
        '-m','1536M','-smp','4','-drive','if=pflash,format=raw,readonly=on,file=ovmf.fd',
        '-drive','file='+disk+',format=raw'+(temporary?',snapshot=on':''),
        '-audiodev',temporary?'wav,id=snd,path=audio-test.wav,out.frequency=48000':'dsound,id=snd,out.frequency=48000',
        '-device','AC97,audiodev=snd',
        '-serial','file:proxima-boot.log','-vga','std','-netdev',
        'user,id=n0,ipv6=off,guestfwd=tcp:10.0.2.100:9009-tcp:'+HOST+':'+port+
        ',guestfwd=tcp:10.0.2.101:9010-tcp:'+HOST+':'+musicPort+
        ',guestfwd=tcp:10.0.2.102:9011-tcp:'+HOST+':'+youtubePort,
        '-device','e1000,netdev=n0'];
    if (temporary) args.push('-monitor','stdio','-no-reboot');
    else if (process.argv.includes('--monitor')) args.push('-monitor','stdio');
    vm=spawn(cmd,args,{stdio:'inherit',windowsHide:false});
    vm.on('error', err=>{ console.error(err.message); stop(1); });
    vm.on('exit', code=>stop(code ?? 1));
    process.on('SIGINT', ()=>vm.kill());
}
start().catch(err=>{console.error(err.message); stop(1);});
