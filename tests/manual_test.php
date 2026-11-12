<?php

use VectorScan\Database;
use VectorScan\Scanner;
use VectorScan\Stream;

$db = new Database(
    ['foo\d+', 'bar', 'BAZ'],
    [Database::FLAG_SOM_LEFTMOST, 0, Database::FLAG_CASELESS],
    [10, 20, 30]
);

var_dump(vectorscan_version(), vectorscan_valid_platform());
var_dump($db->getMode(), $db->getPatternCount(), $db->getSize() > 0);
echo $db->info(), "\n";

$scanner = new Scanner($db);
$matches = $scanner->scan('xx foo123 bar baz');
var_dump($matches);

$seen = [];
$scanner->scan('foo1 bar', function(int $id, int $from, int $to) use (&$seen): bool {
    $seen[] = [$id, $from, $to];
    return true;
});
var_dump($seen);

$halted = $scanner->scan('foo1 foo2 foo3', function(): bool {
    return false;
});
var_dump(count($halted));

$serialized = $db->serialize();
$db2 = Database::deserialize($serialized, Database::MODE_BLOCK);
$scanner2 = new Scanner($db2);
var_dump($scanner2->scan('foo99 BAZ'));

$streamDb = new Database(['a\d+', 'end'], [], [], Database::MODE_STREAM);
$stream = new Stream($streamDb);
var_dump($stream->scan('xx a1'));
var_dump($stream->scan('2 a3'));
var_dump($stream->close());
var_dump($stream->isClosed());

$vectorDb = new Database(['abc'], [], [], Database::MODE_VECTORED);
$vectorScanner = new Scanner($vectorDb);
var_dump($vectorScanner->scanVector(['xxab', 'cyy']));

try {
    new Database(['(']);
} catch (RuntimeException $e) {
    echo "compile error ok: ", $e->getMessage(), "\n";
}
