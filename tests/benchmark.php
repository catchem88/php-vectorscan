<?php

declare(strict_types=1);

use VectorScan\Database;
use VectorScan\Scanner;

function makeData(int $bytes): string
{
    $words = ['alpha', 'bravo', 'charlie', 'delta', 'echo', 'foxtrot', 'golf', 'hotel'];
    $events = [
        'ERROR_APP' . mt_rand(100, 999),
        'WARN_DISK',
        'CRIT_MEM',
        'TIMEOUT_NET',
        'failed to connect',
        'user=admin' . mt_rand(1, 9),
        'ip=10.0.5.7',
        'sessiondeadbeef',
    ];
    $lines = [];
    $size = 0;
    $i = 0;
    mt_srand(12345);
    while($size < $bytes) {
        $line = sprintf(
            '2026-01-01T00:00:%02d.%06d level=%s user=user%d ip=%d.%d.%d.%d session%08x msg=%s ',
            $i % 60,
            mt_rand(0, 999999),
            $words[mt_rand(0, 7)],
            mt_rand(1, 5000),
            mt_rand(1, 223),
            mt_rand(0, 255),
            mt_rand(0, 255),
            mt_rand(1, 254),
            mt_rand(0, 0xffffffff),
            $words[mt_rand(0, 7)]
        );
        if($i % 200 === 0) {
            $line .= $events[($i / 200) % count($events)] . ' ';
        } else if($i % 50 === 0) {
            $line .= 'error' . mt_rand(100, 999) . ' ';
        } else {
            $line .= 'ok ';
        }
        $line .= "\n";
        $lines[] = $line;
        $size += strlen($line);
        $i++;
    }
    return implode('', $lines);
}

function benchmark(callable $fn, int $iterations): array
{
    $fn();
    $times = [];
    $result = null;
    for($i = 0; $i < $iterations; $i++) {
        $start = hrtime(true);
        $result = $fn();
        $times[] = (hrtime(true) - $start) / 1e6;
    }
    sort($times);
    return [
        'min' => $times[0],
        'median' => $times[intdiv(count($times), 2)],
        'result' => $result,
    ];
}

function report(string $name, array $bench, int $bytes, int $iterations): void
{
    $mb = $bytes / 1048576;
    printf(
        "%-28s min=%8.3f ms  median=%8.3f ms  min throughput=%8.1f MB/s  iterations=%d\n",
        $name,
        $bench['min'],
        $bench['median'],
        $mb / ($bench['min'] / 1000),
        $iterations
    );
}

$data = makeData(8 * 1024 * 1024);
$bytes = strlen($data);
echo "payload: ", number_format($bytes), " bytes\n";

$patterns = [
    'ERROR_APP\d{3}',
    'WARN_DISK',
    'CRIT_MEM',
    'TIMEOUT_NET',
    'failed to \w+',
    'user=admin\d',
    'ip=10\.0\.5\.7',
    'sessiondead[0-9a-f]{4}',
];
$pcre = '/(?:ERROR_APP\d{3}|WARN_DISK|CRIT_MEM|TIMEOUT_NET|failed to \w+|user=admin\d|ip=10\.0\.5\.7|sessiondead[0-9a-f]{4})/';

$iterations = 20;

$db = new Database($patterns);
$scanner = new Scanner($db);

$vs = benchmark(function() use ($scanner, $data) {
    return $scanner->scan($data);
}, $iterations);

$vsCount = benchmark(function() use ($scanner, $data) {
    return $scanner->scanCount($data);
}, $iterations);

$pcreCount = 0;
$preg = benchmark(function() use ($pcre, $data, &$pcreCount) {
    $n = preg_match_all($pcre, $data, $m);
    $pcreCount = $n;
    return $n;
}, $iterations);

echo "\nScenario 1: 8 regex patterns, 8 MB payload\n";
report('PHP preg_match_all', $preg, $bytes, $iterations);
report('VectorScan Scanner::scan', $vs, $bytes, $iterations);
report('VectorScan Scanner::scanCount', $vsCount, $bytes, $iterations);
printf("matches: preg=%d, vectorscan=%d (engines report differently)\n", $pcreCount, count($vs['result']));
printf(
    "speedup (min): %.2fx (array scan), %.2fx (count scan)\n",
    $vs['min'] > 0 ? $preg['min'] / $vs['min'] : 0,
    $vsCount['min'] > 0 ? $preg['min'] / $vsCount['min'] : 0
);

$literals = [];
for($i = 0; $i < 1000; $i++) {
    $literals[] = sprintf('token_%04d', $i);
}
$literalData = makeData(4 * 1024 * 1024);
$literalBytes = strlen($literalData);
$pcreMany = '/(?:' . implode('|', $literals) . ')/';

$dbMany = new Database($literals);
$scannerMany = new Scanner($dbMany);

$vsMany = benchmark(function() use ($scannerMany, $literalData) {
    return $scannerMany->scanCount($literalData);
}, 15);

$pregMany = benchmark(function() use ($pcreMany, $literalData) {
    return preg_match_all($pcreMany, $literalData, $m);
}, 15);

echo "\nScenario 2: 1000 literal patterns, 4 MB payload\n";
report('PHP preg_match_all', $pregMany, $literalBytes, 15);
report('VectorScan Scanner::scanCount', $vsMany, $literalBytes, 15);
printf(
    "speedup (min): %.2fx\n",
    $vsMany['min'] > 0 ? $pregMany['min'] / $vsMany['min'] : 0
);
