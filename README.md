# TP-Link VC220-G2U — OpenWrt Portu (VDSL2 + DSA + PPE + WHNAT)

## VDSL2 + DSA + PPE + WHNAT sağlam çalışıyor

Bu portta **VDSL2/ADSL2+ modem**, dahili (on-die) MT7530 **DSA switch**,
donanımsal NAT hızlandırma (**PPE/FOE offload**) ve Wi-Fi donanımsal
hızlandırma (**WHNAT**) birlikte ve kararlı şekilde çalışmaktadır.

**VDSL2 doğrudan imaj yüklendiğinde çalışır (ekstra dosya kopyalamaya gerek yok):**
VDSL2 DMT ABI uyumluluk katmanı (shim) ve PTM yaklaşımı,
[sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme](https://github.com/sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme)
projesinden örnek alınarak geliştirilmiştir. Bunun üzerine daha temiz ve pratik
bir mimari kurduk: kapalı kaynak `tc3162_dmt.ko` dosyasını derleme sırasında
imaja gömmek ya da kullanıcıdan elle temin etmesini istemek yerine, **canlı
VC220-G2U sisteminin kendi dokunulmamış fabrikasyon yedek flash bölümündeki
(`master_slot` / `mtd4`) blob'u ilk açılışta otomatik çıkarıp cihaz içinde
Linux 6.18'e uyarlayarak (`ecnt-dmt-repatch`) yüklemesini sağladık**.
Böylece bu depoda ve üretilen imajlarda **tek bir bayt bile kapalı kaynak
dosya yer almaz**; ilk açılışta ~5 saniyede `/etc/dmt/tc3162_dmt_618.ko`
olarak önbelleğe alınır ve sonraki açılışlarda / `sysupgrade` güncellemelerinde
korunur (`/lib/upgrade/keep.d/ecnt-dmt`).

**ÖNEMLİ: LAN1-4 PORTLARI 100 MBİT (FAST ETHERNET), SADECE ETHERNET WAN PORTU 1000 MBİT (GİGABİT).**

### Donanım

* **SoC:** EcoNet EN751221, MIPS 34Kc @ 900 MHz, big-endian (2 VPE SMP)
* **RAM:** 128 MB DDR
* **Flash:** 128 MB SPI-NAND
* **VDSL2 / ADSL2+ Modem:** Dahili EcoNet DMT PHY + açık kaynak PTM MAC/TPSTC
  köprüsü (`eth1`, GDM2/QDMA1) — **canlı donanımda sağlam doğrulandı** (VDSL2 17a
  Showtime, 0 hata, çift yönlü PTM veri yolu, LuCI DSL durum desteği)
* **Switch:** Dahili (on-die) MT7530 switch (`mt7530-mmio` DSA) — LAN1-4
  10/100 Mbit (Fast Ethernet), Ethernet WAN portu Gigabit
* **Wi-Fi:** İki ayrı radyo çipi — 2.4 GHz MT7592N/MT7603 (`mt7603e`) +
  5 GHz MT7613/MT7663 (`mt7615e` + `mt7663-firmware-ap`, WHNAT)
* **USB:** Yok

### WAN Ayarı (VDSL2 ve Fiber/Ethernet)

#### 1. VDSL2 Telefon Hattı (`eth1` — PTM)
* **Türk Telekom ve Türk Telekom altyapılı ISS'ler (VLAN 35):** **`eth1.35`**
* **Turkcell Superonline altyapısı (VLAN etiketsiz):** **`eth1`**

> VDSL2 hattı `eth1` arayüzü üzerinden gelir; PPPoE kullanıcı adı/şifrenizi
> Türk Telekom için `eth1.35`, Superonline için düz `eth1` cihazına tanımlamanız
> yeterlidir. Hat durumunu LuCI üzerinden (`luci-mod-dsl` + `ucode-mod-math`) veya
> `ubus call dsl metrics` / `cat /proc/ecnt_dsl/status` ile görebilirsiniz.

#### 2. Ethernet WAN (Fiber / ONT)
* **Türk Telekom ve Türk Telekom altyapılı ISS'ler:** `wan.35` (VLAN 35)
* **Turkcell Superonline altyapısı:** düz `wan` (VLAN etiketsiz)

IPTV için ayrı port ayırmak da mümkün — DSA mimarisinde her LAN portu
ayrı bir ağ arayüzü (`lan1`, `lan2`, `lan3`, `lan4`) olarak göründüğü
için, kaynağı değiştirip yeniden derlemeden doğrudan ağ ayarlarından
(Ağ → Arayüzler / VLAN) yapılabiliyor.

**Hatırlatma: VC220-G2U'nun Ethernet WAN portu ve LAN1-4 portları farklı hızda**
(WAN Gigabit, LAN1-4 10/100 Mbit).

### Derleme Talimatları (Ubuntu / Debian)

> **Not:** Yükleme / flaşlama yöntemleri bu depo kapsamında değildir; aşağıda yalnızca kaynak koddan imaj derleme adımları yer alır.

1. **Gerekli derleme araçlarını kurun:**

```bash
sudo apt update
sudo apt install -y build-essential file g++ gawk gettext git libncurses-dev \
  libssl-dev python3 python3-setuptools rsync swig time unzip wget zlib1g-dev zstd
```

2. **Depoyu klonlayın ve feed'leri kurun** (`ecnt-dmt-repatch` için `feeds/packages` içindeki `liblzma`, web arayüzü için `feeds/luci` gereklidir):

```bash
git clone https://github.com/EmreYavuzalp/openwrt-tplink-vc220-g2u-vdsl-tamam.git
cd openwrt-tplink-vc220-g2u-vdsl-tamam
./scripts/feeds update -a
./scripts/feeds install -a
```

3. **Hedef cihazı seçin:**

   `make menuconfig` ile:
   * **Target System:** `EcoNet` (`econet`)
   * **Subtarget:** `EN751221`
   * **Target Profile:** `TP-Link VC220-G2U`
   * *(Önerilen Web Arayüzü + DSL ekranı)* **LuCI → Collections → `luci`** ve **LuCI → Modules → `luci-mod-dsl`** (Türkçe arayüz için ayrıca `luci-i18n-base-tr` ve `luci-i18n-dsl-tr`).

   Veya hızlıca komut satırından hazır `.config` oluşturmak için:

```bash
cat > .config << 'EOF'
CONFIG_TARGET_econet=y
CONFIG_TARGET_econet_en751221=y
CONFIG_TARGET_econet_en751221_DEVICE_tplink_vc220-g2u=y
CONFIG_PACKAGE_luci=y
CONFIG_PACKAGE_luci-mod-dsl=y
CONFIG_PACKAGE_luci-i18n-base-tr=y
CONFIG_PACKAGE_luci-i18n-dsl-tr=y
EOF
make defconfig
```

   > VDSL2 çekirdek ve araç paketleri (`kmod-ecnt-dmt-shim`, `kmod-econet-ptm`,
   > `ecnt-dmt-repatch`, `liblzma`, `ucode-mod-math`) ile Wi-Fi sürücüleri
   > (`kmod-mt7603`, `kmod-mt7615e`, `kmod-mt7663-firmware-ap`) cihaz profiliyle
   > otomatik seçilir; kapalı kaynak herhangi bir dosya eklemeniz gerekmez.

4. **Derlemeyi başlatın:**

```bash
make -j$(nproc)
```

   *(Hata ayıklama gerekirse tek çekirdekle ayrıntılı çıktı almak için `make -j1 V=s` kullanabilirsiniz.)*

5. **Üretilen imajlar:**

   Derleme bittiğinde çıktı dosyaları `bin/targets/econet/en751221/` altında oluşur:
   * `openwrt-econet-en751221-tplink_vc220-g2u-squashfs-factory.bin`
   * `openwrt-econet-en751221-tplink_vc220-g2u-squashfs-sysupgrade.bin`

### Sorumluluk Reddi Beyanı

İşbu kaynak kodu, tarafımızca herhangi bir garanti veya taahhüt verilmeksizin,
"olduğu gibi" esasıyla kamuya sunulmaktadır. Bu yazılımın cihazınıza
yüklenmesinden veya kullanılmasından kaynaklanabilecek her türlü arıza, veri
kaybı veya işlevsel bozulmadan bizzat kullanıcı sorumludur; tarafımıza
herhangi bir sorumluluk veya yükümlülük atfedilemez. Cihazın orijinal (stok)
yazılımına geri döndürülmesi işlemi de tamamen kullanıcının kendi
inisiyatifinde ve sorumluluğundadır. Bu konuda ücretsiz destek hizmetimiz yok.

Kaynak koddan derleyip kendi cihazınıza yüklediğiniz durumda garanti verilmez.
Kaynak kodu, İnternet Servis Sağlayıcınız (ISP) tarafından kiralanan bir cihaza
yüklemeniz durumunda oluşabilecek hukuki sorunlardan ve sözleşme
ihlallerinden sorumlu değiliz.

Kurumsal sorular için: emreyavuzalp2@gmail.com

### Dikkat ve Sınırlar

Bu depo yalnızca GPL kapsamındaki açık kaynak kodunu ve cihaza özel yapılandırma
dosyalarını içerir; hiçbir kapalı kaynak firmware/sürücü dosyası barındırmaz.

Yükleme yöntemleri bu depo kapsamında değildir.

Bu depo **Kolay Menü** sayfalarını içermemektedir.

### Kolay Menü

Stok LuCI'nin üzerine eklenebilen, "Kolay Menü" adlı basitleştirilmiş
sayfalar da geliştirme ağacımızda mevcut (bu açık kaynak depoda yok).
Amaçları, normalde birden fazla ekranda ve teknik bilgi gerektiren
ayarları tek bir sayfaya indirmek: Kolay Kurulum, WireGuard VPN
(road-warrior + QR kod), Misafir Wi-Fi, Wi-Fi Genişletici (WDS/Relayd/
Mesh) gibi sayfalar.

---

## English

### VDSL2 + DSA + PPE + WHNAT Working Rock-Solid

This OpenWrt port for the **TP-Link VC220-G2U** supports the built-in **VDSL2/ADSL2+
modem**, internal MT7530 **DSA switch**, hardware NAT (**PPE/FOE offload**), and
Wi-Fi hardware acceleration (**WHNAT**) together reliably.

**VDSL2 works right out of the box upon flashing (zero proprietary blobs distributed):**
Our VDSL2 DMT ABI shim and PTM driver draw inspiration from
[sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme](https://github.com/sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme).
Building on top of that foundation with a cleaner, self-contained approach,
instead of statically relinking or asking users to supply `tc3162_dmt.ko`
at build time, we engineered the live VC220-G2U system (`ecnt-dmt-shim` +
`ecnt-dmt-repatch`) to **automatically extract, repatch, and load the
device's own factory VDSL blob on-device** from its untouched backup flash
partition (`master_slot` / `mtd4`) on first boot (~5 seconds). Neither this
repository nor the built firmware images contain a single byte of proprietary
code, and `/etc/dmt/tc3162_dmt_618.ko` is cached and preserved across reboots
and `sysupgrade`.

**IMPORTANT: LAN1-4 PORTS ARE 100 Mbit (FAST ETHERNET), ONLY THE ETHERNET WAN PORT IS 1000 Mbit (GIGABIT).**

### Hardware

* **SoC:** EcoNet EN751221, MIPS 34Kc @ 900 MHz, big-endian (2-VPE SMP)
* **RAM:** 128 MB DDR
* **Flash:** 128 MB SPI-NAND
* **VDSL2 / ADSL2+ Modem:** Built-in EcoNet DMT PHY + open-source PTM MAC/TPSTC
  bridge (`eth1`, GDM2/QDMA1) — **live-verified rock-solid** (VDSL2 17a Showtime,
  0 errors, bidirectional PTM data path, LuCI DSL status)
* **Switch:** Internal (on-die) MT7530 switch (`mt7530-mmio` DSA) — LAN1-4 are
  10/100 Mbit (Fast Ethernet), Ethernet WAN port is Gigabit
* **Wi-Fi:** Two separate radio chips — 2.4 GHz MT7592N/MT7603 (`mt7603e`) +
  5 GHz MT7613/MT7663 (`mt7615e` + `mt7663-firmware-ap`, WHNAT)
* **USB:** None

### WAN Configuration (VDSL2 & Fiber/Ethernet)

#### 1. VDSL2 Line (`eth1` — PTM)
* **Türk Telekom & TT-based ISPs (VLAN 35):** **`eth1.35`**
* **Turkcell Superonline (untagged):** **`eth1`**

#### 2. Ethernet WAN (Fiber / ONT)
* **Türk Telekom & TT-based ISPs:** `wan.35` (VLAN 35)
* **Turkcell Superonline:** plain `wan` (untagged)

A dedicated IPTV port can also be set up — on DSA, each LAN port shows
up as its own network interface (`lan1`, `lan2`, `lan3`, `lan4`), so
splitting off a port for IPTV can be done directly from Network → Interfaces / VLAN,
with no source change or rebuild required.

### Build Instructions (Ubuntu / Debian)

> **Note:** Flashing / installation procedures are outside the scope of this repository; only building firmware images from source is covered below.

1. **Install build dependencies:**

```bash
sudo apt update
sudo apt install -y build-essential file g++ gawk gettext git libncurses-dev \
  libssl-dev python3 python3-setuptools rsync swig time unzip wget zlib1g-dev zstd
```

2. **Clone the repository and install feeds** (`liblzma` from `feeds/packages` is required by `ecnt-dmt-repatch`; `feeds/luci` provides LuCI and `luci-mod-dsl`):

```bash
git clone https://github.com/EmreYavuzalp/openwrt-tplink-vc220-g2u-vdsl-tamam.git
cd openwrt-tplink-vc220-g2u-vdsl-tamam
./scripts/feeds update -a
./scripts/feeds install -a
```

3. **Configure target (`make menuconfig` or quick `.config`):**

```bash
cat > .config << 'EOF'
CONFIG_TARGET_econet=y
CONFIG_TARGET_econet_en751221=y
CONFIG_TARGET_econet_en751221_DEVICE_tplink_vc220-g2u=y
CONFIG_PACKAGE_luci=y
CONFIG_PACKAGE_luci-mod-dsl=y
EOF
make defconfig
```

   > The `TP-Link VC220-G2U` profile automatically selects the zero-blob VDSL2 stack
   > (`kmod-ecnt-dmt-shim`, `kmod-econet-ptm`, `ecnt-dmt-repatch`, `liblzma`,
   > `ucode-mod-math`) and Wi-Fi drivers (`kmod-mt7603`, `kmod-mt7615e`,
   > `kmod-mt7663-firmware-ap`). No proprietary files are needed at build time.

4. **Compile:**

```bash
make -j$(nproc)
```

   Output images are placed in `bin/targets/econet/en751221/`:
   * `openwrt-econet-en751221-tplink_vc220-g2u-squashfs-factory.bin`
   * `openwrt-econet-en751221-tplink_vc220-g2u-squashfs-sysupgrade.bin`

### Disclaimer (English)

This source code is provided "as is", without any warranty or commitment
of any kind. The user is solely responsible for any malfunction, data
loss, or damage resulting from installing or using this software on
their device. Restoring the original stock firmware is also entirely at
the user's own risk. No free support is provided.

If you build the software from source and install it on your own
device, no warranty is provided for that device. We are not responsible
for any legal issues or contract violations that may arise if you
install this source code on a device rented from your Internet Service
Provider (ISP).

For corporate questions: emreyavuzalp2@gmail.com

### Caution and Limits (English)

This repository contains only GPL-licensed open-source code and
device-specific configuration files — zero proprietary firmware blobs.

Installation methods are outside the scope of this repository.

This repository does not include the Easy Menu (Kolay Menü) pages.

### Teşekkür / Acknowledgments

* **Caleb James Delisle ([cjdelisle](https://github.com/cjdelisle)):**
  Ethernet sürücüsünün önemli bir kısmı Sayın Caleb James Delisle'ye aittir.
  EcoNet için ethernet projesini başlattığı ve bizi bu çalışmaya cesaretlendirdiği
  için kendisine teşekkürü borç biliriz.
  *(A significant portion of the base EcoNet Ethernet driver belongs to Caleb
  James Delisle — thank you for pioneering EcoNet Ethernet on OpenWrt.)*
* **sarss58 ([sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme](https://github.com/sarss58/vc220-g3u-v2-openwrt-acik-kaynak-derleme)):**
  EcoNet `tc3162_dmt.ko` VDSL2/ADSL2+ ABI uyumluluk katmanı (shim) ve açık
  kaynaklı PTM sürücüsü yaklaşımı bu çalışmadan örnek alınmıştır. Bu değerli
  çalışmayı açık kaynak paylaştıkları için kendilerine çok teşekkür ederiz.
  Biz de bu temeli Linux 6.18 SMP + DSA + PPE üzerine taşıyıp, kapalı kaynak
  dosyayı imaja gömmeden canlı VC220-G2U cihazının kendi fabrikasyon yedek
  bölümünden (`master_slot`) otomatik çıkarıp yamalayarak yükleyeceği sıfır-blob
  mimariyle (`ecnt-dmt-shim` + `ecnt-dmt-repatch`) ileri götürdük.
  *(Our VDSL2 DMT ABI shim and PTM driver were inspired by `sarss58`'s
  pioneering open-source work — many thanks for sharing it! Building on that
  base, we ported it to Linux 6.18 SMP + DSA + PPE and added on-device
  zero-blob automatic extraction, repatching, and loading via `ecnt-dmt-shim`
  + `ecnt-dmt-repatch`.)*

---

### Öne Çıkan Özellikler / Highlighted Features

* **Sıfır-blob VDSL2/ADSL2+ (`ecnt-dmt-shim` + `ecnt-dmt-repatch` + `econet-ptm`):**
  İmaj yüklendiği anda ilk açılışta cihazın kendi `master_slot` bölümünden otomatik
  çıkarım ve yamalama; VDSL2 sağlam Showtime + `eth1` PTM veri yolu + LuCI DSL arayüzü.
* **Donanımsal NAT hızlandırma (PPE/FOE offload):** Yönlendirilen trafik SoC'nin donanım motoruna yüklenir.
* **DSA (Distributed Switch Architecture):** Dahili MT7530 switch mainline Linux DSA ile yönetilir.
* **WHNAT:** Wi-Fi trafiği için WED benzeri donanımsal hızlandırma.
* **NAND flash ve genel kararlılık iyileştirmeleri.**

---

### Español — TP-Link VC220-G2U OpenWrt (VDSL2 + DSA + PPE + WHNAT)

Este repositorio contiene el código fuente **100% abierto (sin blobs propietarios)**
para el router/módem TP-Link VC220-G2U con soporte completo y estable de **VDSL2**,
DSA, aceleración NAT por hardware (PPE/FOE) y WHNAT. Al instalar la imagen, VDSL2
funciona directamente en el primer arranque extrayendo y parcheando automáticamente
el módulo DMT desde la partición de respaldo de fábrica (`master_slot`) del propio dispositivo.
Interfaz VDSL2: `eth1.35` (VLAN 35 / Türk Telekom) o `eth1` (sin VLAN / Superonline).

Para consultas corporativas: emreyavuzalp2@gmail.com

---

### Português — TP-Link VC220-G2U OpenWrt (VDSL2 + DSA + PPE + WHNAT)

Este repositório contém o código-fonte **100% aberto (sem blobs proprietários)**
para o roteador/modem TP-Link VC220-G2U com suporte completo e estável a **VDSL2**,
DSA, aceleração NAT por hardware (PPE/FOE) e WHNAT. Ao instalar a imagem, o VDSL2
funciona diretamente no primeiro boot extraindo e adaptando automaticamente o módulo
DMT da partição de backup de fábrica (`master_slot`) do próprio dispositivo.
Interface VDSL2: `eth1.35` (VLAN 35 / Türk Telekom) ou `eth1` (sem VLAN / Superonline).

Para dúvidas corporativas: emreyavuzalp2@gmail.com
