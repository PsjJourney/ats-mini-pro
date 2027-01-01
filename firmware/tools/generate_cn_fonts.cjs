// Regenerate the existing Chinese subset, including all literal UI/catalogue text.
// Usage: node tools/generate_cn_fonts.cjs <lv_font_conv.js> <font.ttf> [sizes...]
const fs = require('fs');
const path = require('path');
const {execFileSync} = require('child_process');
const main = path.resolve(__dirname, '../main');
const [converter, font, ...requestedSizes] = process.argv.slice(2);
if(!converter || !font) throw new Error('Provide lv_font_conv.js and the source font path');
const sizes = requestedSizes.length ? requestedSizes.map(Number) : [14,16,20,32];
if(sizes.some(size => ![14,16,20,32].includes(size))) throw new Error('Supported sizes: 14,16,20,32');
// Common full station names may be entered through the Web catalogue, rather
// than occurring in the built-in short names (e.g. "总" in the broadcaster).
const chars = new Set('中央广播电视总台环球资讯广播');
for(const size of [14,16,20,32]) {
  const file = path.join(main, `lv_font_cn_${size}.c`);
  if(!fs.existsSync(file)) continue;
  const source = fs.readFileSync(file, 'utf8');
  for(const glyph of source.matchAll(/U\+([0-9a-f]+)/gi)) {
    const cp = parseInt(glyph[1],16); if(cp > 126) chars.add(String.fromCodePoint(cp));
  }
}
for(const name of fs.readdirSync(main).filter(n => /\.(cpp|h)$/.test(n))) {
  const source = fs.readFileSync(path.join(main,name),'utf8');
  for(const literal of source.matchAll(/"(?:\\.|[^"\\])*"/g))
    for(const c of literal[0]) if(c.codePointAt(0)>126) chars.add(c);
}
const symbols = [...chars].sort((a,b)=>a.codePointAt(0)-b.codePointAt(0)).join('');
for(const size of sizes) {
  const output = path.join(main,`lv_font_cn_${size}.c`);
  execFileSync(process.execPath,[path.resolve(converter),'--font',path.resolve(font),'-r','0x20-0x7E',
    '--symbols',symbols,'--size',String(size),'--bpp','4','--format','lvgl','--lv-include','lvgl.h',
    '--lv-font-name',`lv_font_cn_${size}`,'-o',output],{stdio:'inherit'});
  let source = fs.readFileSync(output,'utf8');
  // The 32px font is for station names; do not pull another full symbol font
  // into the app. Smaller UI fonts retain their existing LVGL icon fallbacks.
  if(size !== 32) source = source.replace('.fallback = NULL,',
    `.fallback = &lv_font_montserrat_${size}, /* LVGL symbols missing from the Chinese subset. */`);
  fs.writeFileSync(output,source);
}
console.log(`Generated fonts ${sizes.join(', ')}px: ASCII + ${chars.size} non-ASCII glyphs.`);
