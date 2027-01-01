'use strict';
// A guest requests a list or a 1-based index. The host never accepts paths.
const fs = require('node:fs/promises');
const net = require('node:net');
const path = require('node:path');
const LIMIT = 96 * 1024 * 1024;
const MAX_FILES = 256;

async function checkRoot(root) {
    const st = await fs.lstat(root);
    if (!st.isDirectory() || st.isSymbolicLink()) throw Error('Invalid Music folder');
}
function valid(st) {
    return st.isFile() && !st.isSymbolicLink() && st.nlink===1n && st.size>0n && st.size<=LIMIT;
}
function matches(a,b) {
    return valid(b) && a.dev===b.dev && a.ino===b.ino && a.size===b.size && a.mtimeNs===b.mtimeNs;
}
async function catalogue(root) {
    try { await checkRoot(root); }
    catch (err) { if (err.code==='ENOENT') return []; throw err; }
    const names = await fs.readdir(root,{withFileTypes:true});
    const files = [];
    for (const item of names.sort((a,b)=>a.name.localeCompare(b.name,'ko',{numeric:true}))) {
        if (!item.isFile() || !/\.(mp3|wav)$/i.test(item.name)) continue;
        const file = path.join(root,item.name);
        try {
            const st = await fs.lstat(file,{bigint:true});
            if (valid(st)) files.push({file,name:item.name,st});
        } catch { continue; } // The file can disappear during a refresh.
        if (files.length===MAX_FILES) break;
    }
    return files;
}
function encodeList(files) {
    const data = Buffer.alloc(files.length * 256);
    for (let i=0; i<files.length; ++i) {
        const {name,st}=files[i];
        const pos=i*256;
        data.writeUInt32LE(Number(st.size),pos);
        // Preserve the extension and terminator, even with long UTF-8 names.
        const n=data.write(name.slice(0,-4),pos+4,247,'utf8');
        data.write(name.slice(-4),pos+4+n,4,'ascii');
    }
    return data;
}
async function readOne(root,entry) {
    if (!entry) throw Error('Unknown track');
    await checkRoot(root);
    const {file,st}=entry;
    if (!matches(st,await fs.lstat(file,{bigint:true}))) throw Error('Track changed');
    const handle = await fs.open(file,'r');
    try {
        if (!matches(st,await handle.stat({bigint:true}))) throw Error('Track replaced');
        // Bound even a growing file, and don't send a successful header until
        // the entire payload is available.
        const data=Buffer.allocUnsafe(Number(st.size));
        for (let off=0; off<data.length;) {
            const {bytesRead}=await handle.read(data,off,data.length-off,off);
            if (!bytesRead) throw Error('Incomplete track');
            off+=bytesRead;
        }
        if (!matches(st,await handle.stat({bigint:true}))) throw Error('Track changed');
        return data;
    } finally { await handle.close(); }
}
function write(socket,data) {
    return new Promise((resolve,reject)=>socket.write(data,err=>err?reject(err):resolve()));
}
async function serve(socket,root,debug) {
    let files=[], pending=Buffer.alloc(0);
    for await (const chunk of socket) {
        pending = pending.length ? Buffer.concat([pending,chunk]) : chunk;
        while (pending.length>=8) {
            const magic=pending.readUInt32LE(0), id=pending.readUInt32LE(4);
            pending=pending.subarray(8);
            let data=null;
            if (magic===0x314d5850) {
                try {
                    if (id===0) {
                        files=[];
                        files=await catalogue(root);
                        data=encodeList(files);
                    } else data=await readOne(root,files[id-1]);
                } catch { /* Keep host paths and errors private. */ }
            }
            const header=Buffer.alloc(8);
            header.writeUInt32LE(0x3152584d,0);
            header.writeUInt32LE(data ? data.length : 0xffffffff,4);
            if (debug) console.log('Music request',id,data ? data.length : 'failed');
            await write(socket,header);
            if (data?.length) await write(socket,data);
        }
    }
}
module.exports = function musicShare(root,debug=false) {
    let channel;
    const server = net.createServer(socket=>{
        if (channel) return socket.destroy();
        channel=socket;
        server.close();
        socket.setNoDelay(true);
        if (debug) console.log('Music transport connected');
        serve(socket,root,debug).catch(()=>socket.destroy());
    });
    return {
        listen() {
            return new Promise((resolve,reject)=>{
                server.once('error',reject);
                server.listen(0,'127.0.0.1',()=>resolve(server.address().port));
            });
        },
        close() {
            if (server.listening) server.close();
            channel?.destroy();
        }
    };
};
