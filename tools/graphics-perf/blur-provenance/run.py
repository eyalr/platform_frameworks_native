#!/usr/bin/env python3
"""Test Android source predicates and the request cache with host-side stand-ins."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('android_source', type=Path, help='frameworks/native checkout')
parser.add_argument('--bench', action='store_true', help='also run the CPU microbenchmark')
args = parser.parse_args()

lab = Path(__file__).resolve().parent
requested = (args.android_source /
             'services/surfaceflinger/FrontEnd/RequestedLayerState.cpp').read_text()
consumer = (args.android_source / 'libs/gui/BufferQueueConsumer.cpp').read_text()
composition_engine = args.android_source / 'services/surfaceflinger/CompositionEngine'
request_cache = (composition_engine / 'src/ClientCompositionRequestCache.cpp').read_text()
request_cache_header = (composition_engine / 'include/compositionengine/impl/'
                        'ClientCompositionRequestCache.h').read_text()
start = requested.index('    if (enableBlurBufferReuse) {')
end = requested.index('    if (what & (layer_state_t::eAlphaChanged)) {', start)
decision = requested[start:end].rstrip()
start = consumer.index('        outBuffer->mImmutableUntilRelease =')
end = consumer.index(';', start) + 1
acquire = consumer[start:end].strip()
test = (lab / 'provenance.cpp').read_text().replace('@REQUESTED_STATE_DECISION@', decision)
test = test.replace('@QUEUE_ACQUIRE_DECISION@', acquire)
start = request_cache_header.index('class ClientCompositionRequestCache {')
end = request_cache_header.index('\n};', start) + len('\n};')
test = test.replace('@REQUEST_CACHE_DECLARATION@', request_cache_header[start:end])
namespace_open = 'namespace android::compositionengine::impl {'
start = request_cache.index(namespace_open) + len(namespace_open)
end = request_cache.rindex('} // namespace android::compositionengine::impl')
test = test.replace('@REQUEST_CACHE_IMPLEMENTATION@', request_cache[start:end].strip())
uid_header = (args.android_source / 'services/surfaceflinger/BlurBufferReuse.h').read_text()
start = uid_header.index('inline std::vector<int> parseBlurBufferReuseUids(')
end = uid_header.index('} // namespace', start)
test = test.replace('@BINDER_UID_GUARD@', uid_header[start:end].rstrip())
with tempfile.TemporaryDirectory(prefix='buffer-provenance-') as tmp:
    tmp = Path(tmp)
    source = tmp / 'test.cpp'
    binary = tmp / 'test'
    source.write_text(test)
    cxx = os.environ.get('CXX', 'g++')
    subprocess.run([cxx, '-std=c++20', '-O3', '-Wall', '-Wextra', '-Wconversion', '-Werror',
                    str(source), '-o', str(binary)], check=True)
    subprocess.run([str(binary), *(['--bench'] if args.bench else [])], check=True)
