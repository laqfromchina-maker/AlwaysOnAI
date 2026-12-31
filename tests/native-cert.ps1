# Self-signed loopback test. No API credentials, temporary files or trust-store changes.
$ErrorActionPreference = 'Stop'
$ssl = Get-Command openssl.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
$openssl = if ($ssl) { $ssl.Source } else { Join-Path $env:ProgramFiles 'Git\mingw64\bin\openssl.exe' }
if (!(Test-Path -LiteralPath $openssl -PathType Leaf)) { throw 'Install OpenSSL or Git for Windows on the test host.' }
$bin = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\native'
@'
const tls = require('node:tls');
const {execFile, execFileSync} = require('node:child_process');
const [openssl, ...tests] = process.argv.slice(2);
const pem = execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes',
    '-sha256', '-days', '1', '-subj', '/CN=127.0.0.1', '-addext', 'subjectAltName=IP:127.0.0.1',
    '-keyout', '-', '-out', '-'], {windowsHide:true, stdio:['ignore','pipe','ignore']});
let connections = 0, accepted = false;
const server = tls.createServer({cert:pem, key:pem, minVersion:'TLSv1.2', maxVersion:'TLSv1.2'},
    socket => { accepted = true; socket.end(); });
server.on('connection', () => connections++);
server.listen(0, '127.0.0.1', async () => {
    try {
        for (const exe of tests) {
            const before = connections;
            const result = await require('node:util').promisify(execFile)(exe,
                ['--reject', String(server.address().port)], {timeout:15000, windowsHide:true});
            if (accepted || connections !== before + 1 || !result.stdout.includes('PASS'))
                throw new Error('Expected a single rejected TLS connection.');
            console.log(require('node:path').basename(exe) + '  TLS 1.2 self-signed certificate rejection PASS');
        }
    } catch (error) { console.error(error.message, error.stdout || ''); process.exitCode = 1; }
    finally { server.close(); }
});
'@ | & node.exe - $openssl "$bin\Tests-XP.exe" "$bin\Tests-98.exe"
if ($LASTEXITCODE) { throw 'Certificate rejection test failed.' }
