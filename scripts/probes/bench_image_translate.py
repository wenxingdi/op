"""Compile and run an alternating scalar/row-copy Image::translate microbenchmark.
Run from the repository root on the configured VS2022 x64 developer toolchain.
The generated source and executable stay under workbench/tmp.
"""
import argparse
from pathlib import Path
import os
import subprocess

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'workbench/tmp/translate_bench'
MSVC = Path(r'D:/Program Files/Microsoft Visual Studio/2022/Professional/VC/Tools/MSVC/14.44.35207')
SDK = Path(r'C:/Program Files (x86)/Windows Kits/10')
VERSION = '10.0.26100.0'
SOURCE = r'''
#include "libop/image/Image.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using op::Image;
__declspec(noinline) void scalar(Image &image, unsigned char *source, int pitch) {
    auto destination = image.pdata;
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            *destination++ = source[x * 4];
            *destination++ = source[x * 4 + 1];
            *destination++ = source[x * 4 + 2];
            *destination++ = source[x * 4 + 3];
        }
        source += pitch;
    }
}
__declspec(noinline) void rows(Image &image, unsigned char *source, int pitch) {
    image.translate(source, 4, pitch);
}
using Kernel = void (*)(Image &, unsigned char *, int);
double measure(Kernel fn, Image &image, unsigned char *source, int pitch, int count) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < count; ++i) fn(image, source, pitch);
    const auto stop = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::micro>(stop-start).count() / count;
}
int main() {
    std::mt19937 random(424242);
    for (const auto dimensions : {std::pair<int,int>{1366,768}, {1920,1080}, {3840,2160}}) {
        for (int padding : {0, 28}) for (int direction : {1,-1}) {
            const int width=dimensions.first, height=dimensions.second, stride=width*4+padding;
            std::vector<unsigned char> source(size_t(stride)*height);
            for (auto &byte : source) byte=static_cast<unsigned char>(random());
            auto *begin=source.data()+(direction==1 ? 0 : size_t(height-1)*stride);
            Image old_image, new_image;
            old_image.create(width,height); new_image.create(width,height);
            scalar(old_image,begin,direction*stride); rows(new_image,begin,direction*stride);
            if (std::memcmp(old_image.pdata,new_image.pdata,size_t(width)*height*4)) return 2;
            std::vector<double> before,after;
            const int count=width>2000 ? 8 : 24;
            for (int sample=0;sample<41;++sample) {
                double a,b;
                if (sample%2) { b=measure(rows,new_image,begin,direction*stride,count); a=measure(scalar,old_image,begin,direction*stride,count); }
                else { a=measure(scalar,old_image,begin,direction*stride,count); b=measure(rows,new_image,begin,direction*stride,count); }
                before.push_back(a); after.push_back(b);
            }
            std::sort(before.begin(),before.end()); std::sort(after.begin(),after.end());
            const double a=before[20],b=after[20];
            std::printf("%dx%d padding=%d direction=%d scalar_us=%.3f row_us=%.3f time_saved_pct=%.2f speedup=%.3f\n",width,height,padding,direction,a,b,100*(a-b)/a,a/b);
        }
    }
}
'''

def main(negative_check=False):
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / 'translate_bench.cpp'
    source_text = SOURCE
    if negative_check:
        source_text = source_text.replace('image.translate(source, 4, pitch);',
                                          'image.translate(source, 4, pitch); image.pdata[0] ^= 1;')
    source.write_text(source_text, encoding='utf-8')
    env = dict(os.environ)
    env['INCLUDE'] = ';'.join(map(str, [MSVC/'include', MSVC/'ATLMFC/include'] +
        [SDK/'Include'/VERSION/name for name in ('um','ucrt','shared','winrt','cppwinrt')]))
    env['LIB'] = ';'.join(map(str,[MSVC/'lib/x64',MSVC/'ATLMFC/lib/x64', SDK/'Lib'/VERSION/'um/x64', SDK/'Lib'/VERSION/'ucrt/x64']))
    env['PATH'] = str(MSVC/'bin/Hostx64/x64')+';'+env.get('PATH','')
    executable=OUT/'translate_bench.exe'
    subprocess.run([str(MSVC/'bin/Hostx64/x64/cl.exe'), '/nologo','/O2','/MT','/EHa','/std:c++20','/utf-8','/DUNICODE','/D_UNICODE', '/I'+str(ROOT), str(source), '/Fe:'+str(executable), '/Fo:'+str(OUT/'translate_bench.obj')], env=env, cwd=OUT, check=True)
    result = subprocess.run([str(executable)], cwd=ROOT, env=env, check=False)
    if negative_check:
        if result.returncode != 2:
            raise RuntimeError('Corrupted pixels were not rejected: exit %d' % result.returncode)
        print('NEGATIVE CHECK PASS: one corrupted pixel was rejected before timing')
    else:
        result.check_returncode()

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--negative-check', action='store_true')
    main(parser.parse_args().negative_check)
