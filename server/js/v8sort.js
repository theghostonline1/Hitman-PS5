// Array.prototype.sort with V8's algorithm (TimSort, a port of CPython's listsort, as in V8's
// third_party/v8/builtins/array-sort.tq). Peacock has comparators that are not consistent (they
// ignore one argument or never return 0), and for those the result depends on the exact sequence
// of comparisons. QuickJS's own sort is a different algorithm, so menus and inventories came out in
// a different order than with Node. This makes the order identical.
"use strict";
(function () {
  const MIN_GALLOP = 7;

  function defaultCompare(x, y) {
    const a = String(x), b = String(y);
    return a < b ? -1 : a > b ? 1 : 0;
  }

  function computeMinRun(n) {
    let r = 0;
    while (n >= 64) { r |= n & 1; n >>= 1; }
    return n + r;
  }

  function sortArray(a, cmp) {
    const n = a.length;
    if (n < 2) return;
    const state = { a, cmp, minGallop: MIN_GALLOP, runs: [], tmp: [] };
    // Short arrays: V8 does a plain binary insertion sort (measured against Node 25: lengths up to
    // 7 make exactly the comparisons of binaryInsertionSort from index 1, longer ones TimSort's).
    if (n <= 7) { binaryInsertionSort(state, 0, 0, n); return; }
    let low = 0, remaining = n;
    const minRun = computeMinRun(n);
    while (remaining !== 0) {
      let currentRunLength = countAndMakeRun(state, low, low + remaining);
      if (currentRunLength < minRun) {
        const forced = Math.min(minRun, remaining);
        binaryInsertionSort(state, low, low + currentRunLength, low + forced);
        currentRunLength = forced;
      }
      state.runs.push([low, currentRunLength]);
      mergeCollapse(state);
      low += currentRunLength;
      remaining -= currentRunLength;
    }
    mergeForceCollapse(state);
  }

  // [low, high): the run starting at low, made ascending; returns its length.
  function countAndMakeRun(st, low, high) {
    const a = st.a, cmp = st.cmp;
    const lowPlusOne = low + 1;
    if (lowPlusOne === high) return 1;
    let runLength = 2;
    const elementLow = a[low], elementLowPlusOne = a[lowPlusOne];
    let order = cmp(elementLowPlusOne, elementLow);
    const isDescending = order < 0;
    let previous = elementLowPlusOne;
    for (let idx = lowPlusOne + 1; idx < high; idx++) {
      const current = a[idx];
      order = cmp(current, previous);
      if (isDescending) { if (order >= 0) break; } else { if (order < 0) break; }
      previous = current;
      runLength++;
    }
    if (isDescending) reverseRange(a, low, low + runLength);
    return runLength;
  }

  function reverseRange(a, from, to) {
    let low = from, high = to - 1;
    while (low < high) { const t = a[low]; a[low] = a[high]; a[high] = t; low++; high--; }
  }

  // [low, startArg) is sorted; insert the rest up to high.
  function binaryInsertionSort(st, low, startArg, high) {
    const a = st.a, cmp = st.cmp;
    let start = low === startArg ? startArg + 1 : startArg;
    for (; start < high; start++) {
      let left = low, right = start;
      const pivot = a[start];
      while (left < right) {
        const mid = left + ((right - left) >> 1);
        const order = cmp(pivot, a[mid]);
        if (order < 0) right = mid; else left = mid + 1;
      }
      for (let p = start; p > left; --p) a[p] = a[p - 1];
      a[left] = pivot;
    }
  }

  function mergeCollapse(st) {
    const runs = st.runs;
    while (runs.length > 1) {
      let n = runs.length - 2;
      if (!runInvariantEstablished(runs, n + 1) || !runInvariantEstablished(runs, n)) {
        if (runs[n - 1][1] < runs[n + 1][1]) n--;
        mergeAt(st, n);
      } else if (runs[n][1] <= runs[n + 1][1]) {
        mergeAt(st, n);
      } else break;
    }
  }

  function runInvariantEstablished(runs, n) {
    if (n < 2) return true;
    return runs[n - 2][1] > runs[n - 1][1] + runs[n][1];
  }

  function mergeForceCollapse(st) {
    const runs = st.runs;
    while (runs.length > 1) {
      let n = runs.length - 2;
      if (n > 0 && runs[n - 1][1] < runs[n + 1][1]) n--;
      mergeAt(st, n);
    }
  }

  function mergeAt(st, i) {
    const a = st.a, cmp = st.cmp, runs = st.runs;
    let [baseA, lengthA] = runs[i];
    const [baseB, lengthBArg] = runs[i + 1];
    let lengthB = lengthBArg;
    runs[i] = [baseA, lengthA + lengthB];
    runs.splice(i + 1, 1);
    // Where does b start in a? Elements before that are already in place.
    const keyRight = a[baseB];
    const k = gallopRight(st, a, keyRight, baseA, lengthA, 0);
    baseA += k; lengthA -= k;
    if (lengthA === 0) return;
    // Where does a end in b? Elements after that are already in place.
    const keyLeft = a[baseA + lengthA - 1];
    lengthB = gallopLeft(st, a, keyLeft, baseB, lengthB, lengthB - 1);
    if (lengthB === 0) return;
    if (lengthA <= lengthB) mergeLow(st, baseA, lengthA, baseB, lengthB);
    else mergeHigh(st, baseA, lengthA, baseB, lengthB);
  }

  // Leftmost position in [base, base+length) to insert key; hint is where to start.
  function gallopLeft(st, arr, key, base, length, hint) {
    const cmp = st.cmp;
    let lastOfs = 0, offset = 1;
    const baseHintElement = arr[base + hint];
    let order = cmp(baseHintElement, key);
    if (order < 0) {
      const maxOfs = length - hint;
      while (offset < maxOfs) {
        const offsetElement = arr[base + hint + offset];
        order = cmp(offsetElement, key);
        if (order >= 0) break;
        lastOfs = offset;
        offset = (offset << 1) + 1;
        if (offset <= 0) offset = maxOfs;
      }
      if (offset > maxOfs) offset = maxOfs;
      lastOfs += hint;
      offset += hint;
    } else {
      const maxOfs = hint + 1;
      while (offset < maxOfs) {
        const offsetElement = arr[base + hint - offset];
        order = cmp(offsetElement, key);
        if (order < 0) break;
        lastOfs = offset;
        offset = (offset << 1) + 1;
        if (offset <= 0) offset = maxOfs;
      }
      if (offset > maxOfs) offset = maxOfs;
      const tmp = lastOfs;
      lastOfs = hint - offset;
      offset = hint - tmp;
    }
    lastOfs++;
    while (lastOfs < offset) {
      const m = lastOfs + ((offset - lastOfs) >> 1);
      order = cmp(arr[base + m], key);
      if (order < 0) lastOfs = m + 1; else offset = m;
    }
    return offset;
  }

  // Rightmost position in [base, base+length) to insert key.
  function gallopRight(st, arr, key, base, length, hint) {
    const cmp = st.cmp;
    let lastOfs = 0, offset = 1;
    const baseHintElement = arr[base + hint];
    let order = cmp(key, baseHintElement);
    if (order < 0) {
      const maxOfs = hint + 1;
      while (offset < maxOfs) {
        const offsetElement = arr[base + hint - offset];
        order = cmp(key, offsetElement);
        if (order >= 0) break;
        lastOfs = offset;
        offset = (offset << 1) + 1;
        if (offset <= 0) offset = maxOfs;
      }
      if (offset > maxOfs) offset = maxOfs;
      const tmp = lastOfs;
      lastOfs = hint - offset;
      offset = hint - tmp;
    } else {
      const maxOfs = length - hint;
      while (offset < maxOfs) {
        const offsetElement = arr[base + hint + offset];
        order = cmp(key, offsetElement);
        if (order < 0) break;
        lastOfs = offset;
        offset = (offset << 1) + 1;
        if (offset <= 0) offset = maxOfs;
      }
      if (offset > maxOfs) offset = maxOfs;
      lastOfs += hint;
      offset += hint;
    }
    lastOfs++;
    while (lastOfs < offset) {
      const m = lastOfs + ((offset - lastOfs) >> 1);
      order = cmp(key, arr[base + m]);
      if (order < 0) offset = m; else lastOfs = m + 1;
    }
    return offset;
  }

  function mergeLow(st, baseA, lengthAArg, baseB, lengthBArg) {
    const a = st.a, cmp = st.cmp;
    let lengthA = lengthAArg, lengthB = lengthBArg;
    const tmp = a.slice(baseA, baseA + lengthA);
    let dest = baseA, cursorTemp = 0, cursorB = baseB;
    a[dest++] = a[cursorB++];
    try {
      if (--lengthB === 0) return;
      if (lengthA === 1) { copyB(); return; }
      let minGallop = st.minGallop;
      outer: while (true) {
        let nofWinsA = 0, nofWinsB = 0;
        while (true) {
          const order = cmp(a[cursorB], tmp[cursorTemp]);
          if (order < 0) {
            a[dest++] = a[cursorB++];
            ++nofWinsB; --lengthB; nofWinsA = 0;
            if (lengthB === 0) break outer;
            if (nofWinsB >= minGallop) break;
          } else {
            a[dest++] = tmp[cursorTemp++];
            ++nofWinsA; --lengthA; nofWinsB = 0;
            if (lengthA === 1) { copyB(); return; }
            if (nofWinsA >= minGallop) break;
          }
        }
        ++minGallop;
        let firstIteration = true;
        while (nofWinsA >= MIN_GALLOP || nofWinsB >= MIN_GALLOP || firstIteration) {
          firstIteration = false;
          minGallop = Math.max(1, minGallop - 1);
          st.minGallop = minGallop;
          nofWinsA = gallopRight(st, tmp, a[cursorB], cursorTemp, lengthA, 0);
          if (nofWinsA > 0) {
            for (let i = 0; i < nofWinsA; i++) a[dest + i] = tmp[cursorTemp + i];
            dest += nofWinsA; cursorTemp += nofWinsA; lengthA -= nofWinsA;
            if (lengthA === 1) { copyB(); return; }
            if (lengthA === 0) break outer;
          }
          a[dest++] = a[cursorB++];
          if (--lengthB === 0) break outer;
          nofWinsB = gallopLeft(st, a, tmp[cursorTemp], cursorB, lengthB, 0);
          if (nofWinsB > 0) {
            for (let i = 0; i < nofWinsB; i++) a[dest + i] = a[cursorB + i];
            dest += nofWinsB; cursorB += nofWinsB; lengthB -= nofWinsB;
            if (lengthB === 0) break outer;
          }
          a[dest++] = tmp[cursorTemp++];
          if (--lengthA === 1) { copyB(); return; }
        }
        ++minGallop;
        st.minGallop = minGallop;
      }
    } finally {
      // remaining A (when B ran out) goes after dest
      if (lengthA > 0 && !done) for (let i = 0; i < lengthA; i++) a[dest + i] = tmp[cursorTemp + i];
    }
    var done;
    function copyB() {
      // lengthA === 1: copy rest of B, then the last A element
      for (let i = 0; i < lengthB; i++) a[dest + i] = a[cursorB + i];
      a[dest + lengthB] = tmp[cursorTemp];
      done = true;
    }
  }

  function mergeHigh(st, baseA, lengthAArg, baseB, lengthBArg) {
    const a = st.a, cmp = st.cmp;
    let lengthA = lengthAArg, lengthB = lengthBArg;
    const tmp = a.slice(baseB, baseB + lengthB);
    let dest = baseB + lengthB - 1, cursorTemp = lengthB - 1, cursorA = baseA + lengthA - 1;
    a[dest--] = a[cursorA--];
    let done = false;
    const copyA = () => {
      // lengthB === 1: move rest of A up, then put the single B element in front
      dest -= lengthA; cursorA -= lengthA;
      for (let i = lengthA - 1; i >= 0; i--) a[dest + 1 + i] = a[cursorA + 1 + i];
      a[dest] = tmp[cursorTemp];
      done = true;
    };
    try {
      if (--lengthA === 0) return;
      if (lengthB === 1) { copyA(); return; }
      let minGallop = st.minGallop;
      outer: while (true) {
        let nofWinsA = 0, nofWinsB = 0;
        while (true) {
          const order = cmp(tmp[cursorTemp], a[cursorA]);
          if (order < 0) {
            a[dest--] = a[cursorA--];
            ++nofWinsA; --lengthA; nofWinsB = 0;
            if (lengthA === 0) break outer;
            if (nofWinsA >= minGallop) break;
          } else {
            a[dest--] = tmp[cursorTemp--];
            ++nofWinsB; --lengthB; nofWinsA = 0;
            if (lengthB === 1) { copyA(); return; }
            if (nofWinsB >= minGallop) break;
          }
        }
        ++minGallop;
        let firstIteration = true;
        while (nofWinsA >= MIN_GALLOP || nofWinsB >= MIN_GALLOP || firstIteration) {
          firstIteration = false;
          minGallop = Math.max(1, minGallop - 1);
          st.minGallop = minGallop;
          let k = gallopRight(st, a, tmp[cursorTemp], baseA, lengthA, lengthA - 1);
          nofWinsA = lengthA - k;
          if (nofWinsA > 0) {
            dest -= nofWinsA; cursorA -= nofWinsA;
            for (let i = nofWinsA - 1; i >= 0; i--) a[dest + 1 + i] = a[cursorA + 1 + i];
            lengthA -= nofWinsA;
            if (lengthA === 0) break outer;
          }
          a[dest--] = tmp[cursorTemp--];
          if (--lengthB === 1) { copyA(); return; }
          k = gallopLeft(st, tmp, a[cursorA], 0, lengthB, lengthB - 1);
          nofWinsB = lengthB - k;
          if (nofWinsB > 0) {
            dest -= nofWinsB; cursorTemp -= nofWinsB;
            for (let i = 0; i < nofWinsB; i++) a[dest + 1 + i] = tmp[cursorTemp + 1 + i];
            lengthB -= nofWinsB;
            if (lengthB === 1) { copyA(); return; }
            if (lengthB === 0) break outer;
          }
          a[dest--] = a[cursorA--];
          if (--lengthA === 0) break outer;
        }
        ++minGallop;
        st.minGallop = minGallop;
      }
    } finally {
      if (lengthB > 0 && !done) for (let i = 0; i < lengthB; i++) a[dest - (lengthB - 1) + i] = tmp[i];
    }
  }

  // V8 copies elements into a work array, sorts the defined ones and puts undefined at the end
  // (holes after that) without calling the comparator for them.
  function v8sort(comparefn) {
    if (comparefn !== undefined && typeof comparefn !== "function") throw new TypeError("The comparison function must be either a function or undefined");
    const obj = Object(this);
    const len = Math.min(Math.max(Number(obj.length) || 0, 0), 2 ** 32 - 1) >>> 0;
    const work = [];
    let undefCount = 0;
    for (let i = 0; i < len; i++) {
      if (!(i in obj)) continue;
      const v = obj[i];
      if (v === undefined) undefCount++;
      else work.push(v);
    }
    const cmp = comparefn === undefined ? defaultCompare : (x, y) => { const r = +comparefn(x, y); return r !== r ? 0 : r; };
    sortArray(work, cmp);
    let i = 0;
    for (; i < work.length; i++) obj[i] = work[i];
    for (let u = 0; u < undefCount; u++, i++) obj[i] = undefined;
    for (; i < len; i++) delete obj[i];
    return obj;
  }

  Object.defineProperty(Array.prototype, "sort", { value: v8sort, writable: true, configurable: true, enumerable: false });
  if (Array.prototype.toSorted) {
    Object.defineProperty(Array.prototype, "toSorted", {
      value: function (comparefn) { const copy = Array.from(this); return v8sort.call(copy, comparefn); },
      writable: true, configurable: true, enumerable: false,
    });
  }
  globalThis.__v8sort = v8sort;
})();
