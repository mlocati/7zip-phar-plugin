<?php

/*
 * Usage: php -d phar.readonly=0 -d extension=bz2 -d extension=openssl tests/run.php <phar.dll> [<7-Zip directory>]
 *
 * The test archives are generated on the fly, in a temporary directory.
 * 7-Zip is copied there too, so that the installed one is left untouched.
 */

declare(strict_types=1);

set_error_handler(static function (int $code, string $message, string $file, int $line): never {
    throw new ErrorException($message, 0, $code, $file, $line);
});

if (!isset($argv[1]) || !is_file($argv[1])) {
    fwrite(STDERR, "Usage: php tests/run.php <phar.dll> [<7-Zip directory>]\n");
    exit(2);
}
foreach (['zlib', 'bz2', 'openssl'] as $extension) {
    if (!extension_loaded($extension)) {
        fwrite(STDERR, "The {$extension} PHP extension is required\n");
        exit(2);
    }
}
if (!Phar::canWrite()) {
    fwrite(STDERR, "phar.readonly must be off\n");
    exit(2);
}

$sevenZipDir = $argv[2] ?? getenv('ProgramFiles') . '\7-Zip';
$tmp = sys_get_temp_dir() . '\7zip-phar-' . bin2hex(random_bytes(6));
mkdir("{$tmp}\\7z\\Formats", 0777, true);
copy("{$sevenZipDir}\\7z.exe", "{$tmp}\\7z\\7z.exe");
copy("{$sevenZipDir}\\7z.dll", "{$tmp}\\7z\\7z.dll");
copy($argv[1], "{$tmp}\\7z\\Formats\\phar.dll");

$contents = [
    'index.php' => "<?php echo 'Hello';\n",
    'empty.txt' => '',
    'src/Deep/Er/File.php' => str_repeat("<?php // some compressible text\n", 5000),
    'random.bin' => random_bytes(700000),
    'unicode/perché-日本.txt' => 'unicode',
];
const TIMESTAMP = 1500000000;

function sevenZip(string ...$args): array
{
    global $tmp;
    $process = proc_open(["{$tmp}\\7z\\7z.exe", ...$args, '-sccUTF-8', '-bd', '-y'], [1 => ['pipe', 'w'], 2 => ['redirect', 1]], $pipes);
    $output = stream_get_contents($pipes[1]);

    return [proc_close($process), $output];
}

function build(string $name, ?callable $customize = null): string
{
    global $tmp, $contents;
    $path = "{$tmp}\\{$name}.phar";
    $phar = new Phar($path, 0, "{$name}-alias.phar");
    $phar->startBuffering();
    foreach ($contents as $file => $data) {
        $phar[$file] = $data;
    }
    $phar->addEmptyDir('emptydir');
    $phar['index.php']->setMetadata(['some' => 'metadata']);
    $phar->setMetadata(['global' => 'metadata']);
    if ($customize) {
        $customize($phar);
    }
    $phar->stopBuffering();
    unset($phar);

    return $path;
}

/** Copy the phar to a new file, after having changed its bytes */
function alter(string $source, string $name, callable $callback): string
{
    global $tmp;
    $path = "{$tmp}\\{$name}";
    file_put_contents($path, $callback(file_get_contents($source)));

    return $path;
}

/** Hand-written phar, for what the phar extension refuses to create */
function rawPhar(array $files, string $stub = "<?php __HALT_COMPILER(); ?>\r\n", int $flags = 0): string
{
    $manifest = '';
    foreach ($files as $name => $data) {
        $manifest .= pack('V', strlen($name)) . $name . pack('V6', strlen($data), TIMESTAMP, strlen($data), crc32($data), 0644 | $flags, 0);
    }
    $manifest = pack('V', count($files)) . "\x11\x10" . pack('V3', 0, 0, 0) . $manifest;

    return $stub . pack('V', strlen($manifest)) . $manifest . implode('', $files);
}

function readTree(string $dir): array
{
    $result = [];
    $iterator = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($dir, FilesystemIterator::SKIP_DOTS), RecursiveIteratorIterator::SELF_FIRST);
    foreach ($iterator as $item) {
        $name = str_replace('\\', '/', substr($item->getPathname(), strlen($dir) + 1));
        $result[$name] = $item->isDir() ? null : file_get_contents($item->getPathname());
    }
    ksort($result);

    return $result;
}

function extractAll(string $archive): array
{
    global $tmp;
    $dir = "{$tmp}\\out-" . bin2hex(random_bytes(6));
    [$exitCode, $output] = sevenZip('x', $archive, "-o{$dir}");

    return [$exitCode, $output, is_dir($dir) ? readTree($dir) : [], $dir];
}

function check(bool $condition, string $message, string $details = ''): void
{
    if (!$condition) {
        throw new RuntimeException(rtrim("{$message}\n{$details}"));
    }
}

function checkValid(string $archive, string ...$expectedInListing): void
{
    global $contents;
    [$exitCode, $output] = sevenZip('l', '-slt', $archive);
    check($exitCode === 0, 'listing failed', $output);
    foreach ($expectedInListing as $expected) {
        check(str_contains($output, $expected), "'{$expected}' not found in the listing", $output);
    }
    [$exitCode, $output] = sevenZip('t', $archive);
    check($exitCode === 0 && str_contains($output, 'Everything is Ok'), 'test failed', $output);
    [$exitCode, $output, $tree] = extractAll($archive);
    check($exitCode === 0, 'extraction failed', $output);
    $expectedTree = $contents + ['emptydir' => null, 'src' => null, 'src/Deep' => null, 'src/Deep/Er' => null, 'unicode' => null];
    ksort($expectedTree);
    // The stub, and in tar and zip based phars also the signature, the metadata, ...
    $tree = array_filter($tree, static fn (string $name) => $name !== '.phar' && !str_starts_with($name, '.phar/'), ARRAY_FILTER_USE_KEY);
    check($tree === $expectedTree, 'extracted files differ', implode("\n", array_keys($tree)));
}

function checkInvalid(string $archive, string $expected): void
{
    [$exitCode, $output] = sevenZip('t', $archive);
    check($exitCode === 2, "exit code is {$exitCode} instead of 2", $output);
    check(str_contains($output, $expected), "'{$expected}' not found in the output", $output);
}

$isPhar = 'Type = Phar';
$tests = [
    'plugin is loaded' => static function (): void {
        [, $output] = sevenZip('i');
        check((bool) preg_match('/\bPhar\s+phar\b/', $output), 'format not listed', $output);
    },
    'uncompressed' => static fn () => checkValid(build('plain'), $isPhar, 'Method = Store', 'Comment = Phar alias: plain-alias.phar', 'Modified = '),
    'gz entries' => static fn () => checkValid(build('gz', static fn (Phar $p) => $p->compressFiles(Phar::GZ)), $isPhar, 'Method = Deflate'),
    'bz2 entries' => static fn () => checkValid(build('bz2', static fn (Phar $p) => $p->compressFiles(Phar::BZ2)), $isPhar, 'Method = BZip2'),
    'mixed entries' => static fn () => checkValid(build('mixed', static function (Phar $p): void {
        $p['src/Deep/Er/File.php']->compress(Phar::GZ);
        $p['random.bin']->compress(Phar::BZ2);
    }), $isPhar, 'Method = Store Deflate BZip2'),
    'custom stub' => static fn () => checkValid(build('stub', static fn (Phar $p) => $p->setStub("#!/usr/bin/env php\n<?php\n// " . str_repeat('x', 300000) . "\n__halt_compiler(); ?>")), $isPhar),
    'stub is shown' => static function (): void {
        foreach (['default' => null, 'custom' => "#!/usr/bin/env php\n<?php echo 'perché';\n__HALT_COMPILER(); ?>"] as $name => $stub) {
            $path = build("show-stub-{$name}", static fn (Phar $p) => $stub === null ? $p->compressFiles(Phar::GZ) : $p->setStub($stub));
            [$exitCode, $output, $tree] = extractAll($path);
            check($exitCode === 0 && $tree['.phar/stub.php'] === (new Phar($path))->getStub(), "wrong {$name} stub", $output);
        }
        [, $output] = sevenZip('l', '-slt', $path);
        check((bool) preg_match('/^Path = \.phar\\\\stub\.php\r?$/m', $output), 'stub not listed', $output);
    },
    'token across chunks' => static function () use ($isPhar): void {
        foreach ([262144 - 9, 262144 - 17, 262144] as $offset) {
            checkValid(build("chunk{$offset}", static fn (Phar $p) => $p->setStub('<?php ' . str_repeat(' ', $offset - 6) . '__HALT_COMPILER(); ?>')), $isPhar);
        }
    },
];
foreach (['MD5' => Phar::MD5, 'SHA-1' => Phar::SHA1, 'SHA-256' => Phar::SHA256, 'SHA-512' => Phar::SHA512] as $name => $algorithm) {
    $tests["{$name} signature"] = static fn () => checkValid(build("signature-{$name}", static fn (Phar $p) => $p->setSignatureAlgorithm($algorithm)), $isPhar, "{$name} signature: OK");
}
$tests += [
    'OpenSSL signature' => static function () use ($isPhar): void {
        $config = getenv('OPENSSL_CONF') ?: dirname(PHP_BINARY) . '\extras\ssl\openssl.cnf';
        $key = openssl_pkey_new(['private_key_bits' => 2048, 'config' => $config]);
        openssl_pkey_export($key, $pem, null, ['config' => $config]);
        checkValid(build('openssl', static fn (Phar $p) => $p->setSignatureAlgorithm(Phar::OPENSSL, $pem)), $isPhar, 'OpenSSL signature: NOT VERIFIED');
    },
    'unsigned' => static function () use ($tmp, $isPhar): void {
        file_put_contents("{$tmp}\\unsigned.phar", rawPhar(['a/b.txt' => 'test']));
        [$exitCode, $output, $tree] = extractAll("{$tmp}\\unsigned.phar");
        check($exitCode === 0 && $tree === ['.phar' => null, '.phar/stub.php' => "<?php __HALT_COMPILER(); ?>\r\n", 'a' => null, 'a/b.txt' => 'test'], 'extraction failed', $output);
        [, $output] = sevenZip('l', '-slt', "{$tmp}\\unsigned.phar");
        check(str_contains($output, $isPhar) && str_contains($output, 'not signed'), 'wrong listing', $output);
    },
    'no newline after the stub' => static function () use ($tmp): void {
        foreach (['<?php __HALT_COMPILER();', '<?php __HALT_COMPILER(); ?>', "<?php __HALT_COMPILER();\n?>\n"] as $i => $stub) {
            file_put_contents("{$tmp}\\stub-end-{$i}.phar", rawPhar(['a.txt' => 'test'], $stub));
            [$exitCode, $output, $tree] = extractAll("{$tmp}\\stub-end-{$i}.phar");
            check($exitCode === 0 && $tree === ['.phar' => null, '.phar/stub.php' => $stub, 'a.txt' => 'test'], "extraction failed for stub {$i}", $output);
        }
    },
    'without extension' => static fn () => checkValid(alter(build('noext'), 'noext', static fn (string $s) => $s), $isPhar),
    'whole file compressed' => static function () use ($tmp, $isPhar): void {
        foreach (['gz' => Phar::GZ, 'bz2' => Phar::BZ2] as $extension => $compression) {
            $phar = new Phar(build("whole-{$extension}"));
            $phar->compress($compression);
            unset($phar);
            [$exitCode, $output, $tree, $dir] = extractAll("{$tmp}\\whole-{$extension}.phar.{$extension}");
            check($exitCode === 0 && array_keys($tree) === ["whole-{$extension}.phar"], 'wrong outer archive', $output . implode("\n", array_keys($tree)));
            checkValid("{$dir}\\whole-{$extension}.phar", $isPhar);
        }
    },
    'tar and zip based' => static function () use ($tmp): void {
        foreach (['tar' => Phar::TAR, 'zip' => Phar::ZIP] as $extension => $format) {
            $phar = new Phar(build("based-{$extension}"));
            $phar->convertToExecutable($format);
            unset($phar);
            rename("{$tmp}\\based-{$extension}.phar.{$extension}", "{$tmp}\\{$extension}-renamed.phar");
            checkValid("{$tmp}\\{$extension}-renamed.phar", "Type = {$extension}");
        }
    },
    'corrupted content' => static fn () => checkInvalid(alter(build('crc'), 'crc-bad.phar', static fn (string $s) => str_replace("echo 'Hello'", "echo 'Hallo'", $s)), 'CRC Failed'),
    'corrupted compressed content' => static fn () => checkInvalid(alter(build('data', static fn (Phar $p) => $p->compressFiles(Phar::GZ)), 'data-bad.phar', static fn (string $s) => substr_replace($s, str_repeat("\xFF", 5000), -400000, 5000)), ' : random.bin'),
    'corrupted stub' => static fn () => checkInvalid(alter(build('sig'), 'sig-bad.phar', static fn (string $s) => '<?PHP' . substr($s, 5)), 'The phar signature does not match'),
    'missing signature' => static fn () => checkInvalid(alter(build('nosig'), 'nosig-bad.phar', static fn (string $s) => substr($s, 0, -4) . 'XXXX'), 'The phar signature is missing or broken'),
    'truncated' => static fn () => checkInvalid(alter(build('trunc'), 'trunc-bad.phar', static fn (string $s) => substr($s, 0, -300000)), 'Unexpected end of'),
    'unknown compression' => static function () use ($tmp): void {
        file_put_contents("{$tmp}\\method.phar", rawPhar(['a.txt' => 'test'], flags: 0x4000));
        checkInvalid("{$tmp}\\method.phar", 'Unsupported Method');
    },
    'path traversal' => static function () use ($tmp): void {
        file_put_contents("{$tmp}\\traversal.phar", rawPhar(['../../evil1.txt' => 'x', '..\..\evil2.txt' => 'x', 'C:/evil3.txt' => 'x', '/evil4.txt' => 'x']));
        [, $output, $tree] = extractAll("{$tmp}\\traversal.phar");
        check(count(array_filter($tree, 'is_string')) === 5, 'some files are outside of the destination directory', $output . implode("\n", array_keys($tree)));
    },
    'not a phar' => static function () use ($tmp): void {
        file_put_contents("{$tmp}\\no.phar", "<?php\necho 'no';\n");
        checkInvalid("{$tmp}\\no.phar", 'Cannot open the file as');
        file_put_contents("{$tmp}\\data.phar", "<?php\n__HALT_COMPILER(); ?>\nsome data that is not a manifest");
        checkInvalid("{$tmp}\\data.phar", 'Cannot open the file as');
    },
    'malformed manifests' => static function () use ($tmp): void {
        $valid = rawPhar(['a/b.txt' => 'test', 'c.txt' => str_repeat('x', 100)]);
        $start = strpos($valid, "\r\n") + 2;
        mkdir("{$tmp}\\fuzz");
        mt_srand(1);
        for ($i = 0; $i < 300; $i++) {
            $data = $valid;
            for ($j = mt_rand(1, 4); $j > 0; $j--) {
                $data[mt_rand($start, strlen($data) - 105)] = [chr(mt_rand(0, 255)), "\xFF", "\x00", "\x7F"][mt_rand(0, 3)];
            }
            file_put_contents("{$tmp}\\fuzz\\{$i}.phar", $data);
        }
        // A crash would result in a different exit code, and in a missing summary
        [$exitCode, $output] = sevenZip('t', "{$tmp}\\fuzz\\*.phar");
        check($exitCode === 2 && str_contains($output, 'Archives: 300'), "exit code {$exitCode}", $output);
    },
];

$failures = 0;
foreach ($tests as $name => $test) {
    try {
        $test();
        echo "[ OK ] {$name}\n";
    } catch (Throwable $x) {
        $failures++;
        echo "[FAIL] {$name}\n", preg_replace('/^/m', '       ', trim($x->getMessage())), "\n";
    }
}

if ($failures === 0) {
    $items = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($tmp, FilesystemIterator::SKIP_DOTS), RecursiveIteratorIterator::CHILD_FIRST);
    foreach ($items as $item) {
        chmod($item->getPathname(), 0777);
        $item->isDir() ? rmdir($item->getPathname()) : unlink($item->getPathname());
    }
    rmdir($tmp);
    echo "\nAll the tests passed\n";
} else {
    echo "\n{$failures} tests failed; files kept in {$tmp}\n";
}
exit($failures === 0 ? 0 : 1);
