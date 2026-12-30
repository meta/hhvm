<?hh
namespace A;
use A as B;
class SplPriorityQueue {
    const EXTR_DATA = 2;
}
function f1($x = SplPriorityQueue::EXTR_DATA) :mixed{
    \var_dump($x);
}
function f2($x = \SplPriorityQueue::EXTR_DATA) :mixed{
    \var_dump($x);
}
function f3($x = \A\SplPriorityQueue::EXTR_DATA) :mixed{
    \var_dump($x);
}
function f4($x = B\SplPriorityQueue::EXTR_DATA) :mixed{
    \var_dump($x);
}
<<__EntryPoint>> function main(): void {
\var_dump(SplPriorityQueue::EXTR_DATA);
\var_dump(\SplPriorityQueue::EXTR_DATA);
\var_dump(B\SplPriorityQueue::EXTR_DATA);
\var_dump(\A\SplPriorityQueue::EXTR_DATA);
f1();
f2();
f3();
f4();
}
