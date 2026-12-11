#include <SFML/Graphics.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <optional>
#include <random>
#include <sstream>
#include <utility>
#include <vector>

using namespace sf;

// 两种噪声都用二维数组存，noise[y][x]是第y行第x列的灰度阈值
using NoiseMatrix = std::vector<std::vector<std::uint8_t>>;

// 边长小于128时现场生成，128及以上从对应目录读取PNG
constexpr unsigned int minPrecomputedNoiseSide = 128;
constexpr unsigned int maxNoiseSide = 1024;

// 保存当前尺寸目录里的PNG路径及预览中正在使用的下标
struct BlueNoiseFiles
{
    std::vector<std::filesystem::path> paths;
    std::size_t index = 0;
};

// 保存噪声方块的尺寸，以及它铺到抖动输入图像上时的缩放、平移参数
// 抖动结果与噪声预览共用这份参数，两个窗口会采样同一套阈值
// 缩放和平移都以参与抖动的像素为单位。缩小显示时，一个抖动像素对应一个窗口像素
// offset.x和offset.y的正值分别向右和向下移动
struct NoiseSettings
{
    unsigned int side = 256; // 启动时读取256×256目录里的第一张蓝噪声
    float scale = 1.f;       // 每个噪声格占的宽度，2表示占2×2个抖动输入像素
    Vector2i offset{};       // 默认是(0, 0)，让噪声方块从抖动输入图像的左上角开始平铺
};

// 抖动调色盘
struct DitherPalette
{
    Color dark;
    Color light;
};

// 每张测试图用std::pair保存文件路径和主窗口标题
// 路径相对于运行目录，Code Runner运行时会切到源码所在目录
// 下标0是启动时加载的图片，之后每次按Q就按列表顺序循环换图
constexpr std::array imageSources{
    std::pair{"img/Hisui.jpg", "Hisui"},
    std::pair{"img/liam-appelbe-dither-test.png", "Liam Appelbe test image"}};

// 当前测试图的灰度图、两张纹理，以及绘制它们时使用的View
struct DitherImage
{
    Image grayscale;         // CPU上的灰度图，用来逐像素和噪声阈值比较
    Texture originalTexture; // 按1时显示的原图
    Texture ditherTexture;   // 与参与抖动的灰度图尺寸一致
    View originalView;
    View ditherView;
};

// 主窗口可以显示原图，也可以用白噪声或蓝噪声作为阈值来显示抖动结果
enum class DisplayMode
{
    Original,
    WhiteNoise,
    BlueNoise
};

// 记录本帧处理完按键后的噪声参数和显示模式，以及待执行的切图和更新噪声请求
struct InputActions
{
    NoiseSettings settings;
    DisplayMode displayMode = DisplayMode::WhiteNoise;
    bool switchImage = false;
    bool refreshNoise = false;
};

// 告诉编译器有这个类型，完整定义放在蓝噪声生成算法旁边
struct BlueNoisePattern;

// 函数声明
bool LoadImg(const std::filesystem::path &imagePath, Image &image);
bool Init(RenderWindow &window, RenderWindow &noiseWindow, Vector2u imageSize, const char *title);
Image MakeGrayscale(const Image &image);
std::optional<Image> ShrinkImage(const Texture &original, Vector2u size);
bool PrepareDitherImage(const RenderWindow &window, const Image &original, DitherImage &current);
NoiseMatrix GenerateWhiteNoise(unsigned int side, std::mt19937 &generator);
std::vector<double> MakeWrappedGaussian(unsigned int side);
void SetBlueNoisePoint(BlueNoisePattern &pattern, std::size_t index, bool occupied,
                       unsigned int side, const std::vector<double> &weights);
std::size_t FindBlueNoiseCell(const BlueNoisePattern &pattern, bool cluster);
NoiseMatrix GenerateBlueNoise(unsigned int side, std::mt19937 &generator);
std::vector<std::filesystem::path> FindBlueNoiseFiles(unsigned int side);
bool LoadBlueNoise(const std::filesystem::path &path, unsigned int side, NoiseMatrix &noise);
bool RefreshBlueNoise(unsigned int side, std::mt19937 &generator, NoiseMatrix &noise, BlueNoiseFiles &files);
std::vector<unsigned int> MapNoiseAxis(unsigned int length, unsigned int side, float scale, int offset);
void Dither_noise(const Image &grayscale, const NoiseMatrix &noise,
                  const NoiseSettings &settings, const DitherPalette &palette,
                  std::vector<std::uint8_t> &output);
Image MakeNoisePreview(const NoiseMatrix &whiteNoise, const NoiseMatrix &blueNoise, const NoiseSettings &settings);
InputActions HandleInput(RenderWindow &window, RenderWindow &noiseWindow,
                         const NoiseSettings &currentSettings, DisplayMode displayMode);
bool SwitchToNextImage(RenderWindow &window, DitherImage &image, std::size_t &imageIndex,
                       Sprite &original, Sprite &ditherSprite);
bool UpdateNoisePreview(RenderWindow &noiseWindow, Texture &noiseTexture, Sprite &noiseSprite,
                        const NoiseMatrix &whiteNoise, const NoiseMatrix &blueNoise,
                        const NoiseSettings &settings, const BlueNoiseFiles &blueNoiseFiles);
bool Mainloop(RenderWindow &window, RenderWindow &noiseWindow, DitherImage &image, const DitherPalette &palette);

// 程序入口，这里设置抖动结果使用的亮色、暗色
// 先读取第一张测试图，再用Init创建两个窗口，按主窗口尺寸准备纹理后进入Mainloop
// 正常退出返回0，读图、初始化或主循环失败时返回1
int main()
{
    // 抖动结果的Macintosh配色，换配色时改这两组RGB
    const DitherPalette palette{
        Color(51, 51, 25),   // 暗色 #333319
        Color(229, 255, 255) // 亮色 #E5FFFF
    };

    Image firstImage;
    const auto &[path, title] = imageSources.front();
    if (!LoadImg(path, firstImage))
        return 1;

    RenderWindow window;
    RenderWindow noiseWindow;
    if (!Init(window, noiseWindow, firstImage.getSize(), title))
        return 1;

    DitherImage image;
    if (!PrepareDitherImage(window, firstImage, image))
        return 1;

    return Mainloop(window, noiseWindow, image, palette) ? 0 : 1;
}

// 函数实现
// 从imagePath读取原图，把读到的像素存进image，供后面显示原图和计算灰度使用
// 读取成功返回true，失败时在控制台输出文件路径并返回false
bool LoadImg(const std::filesystem::path &imagePath, Image &image)
{
    if (!image.loadFromFile(imagePath))
    {
        std::cerr << "读取图片失败：" << imagePath.u8string() << '\n';
        return false;
    }

    return true;
}

// 根据第一张图和桌面大小创建两个窗口，并把噪声预览放在主窗口右侧
// imageSize是第一张图的宽高，title是主窗口初始标题
// 这里确定两个窗口的尺寸和摆放，换图时由PrepareDitherImage调整主窗口里的绘制区域
// 两个窗口都成功打开时返回true
bool Init(RenderWindow &window, RenderWindow &noiseWindow, Vector2u imageSize, const char *title)
{
    const auto [width, height] = imageSize;
    const auto [desktopWidth, desktopHeight] = VideoMode::getDesktopMode().size;
    // 两张正方形噪声图并排显示，中间留一条分隔带
    const unsigned int noisePanelSide = std::max(1u, std::min(320u, desktopWidth / 6));
    const unsigned int noiseWindowWidth = 2 * noisePanelSide + std::max(1u, noisePanelSide / 16);

    // 给右边的噪声窗口留出位置，再按屏幕宽高计算原图的显示比例
    const float availableWidth = std::max(1.f, desktopWidth * 0.9f - noiseWindowWidth);
    const float scale = std::min({1.f, availableWidth / width, desktopHeight * 0.85f / height});
    const Vector2u windowSize{
        std::max(1u, static_cast<unsigned int>(width * scale)),
        std::max(1u, static_cast<unsigned int>(height * scale))};
    window.create(VideoMode(windowSize), title, Style::Titlebar | Style::Close);
    window.setFramerateLimit(60);

    noiseWindow.create(VideoMode({noiseWindowWidth, noisePanelSide}), "White (left) | Blue (right)",
                       Style::Titlebar | Style::Close);
    // 把噪声窗口放在主窗口右侧，方便对照
    const Vector2i windowPosition{24, 64};
    window.setPosition(windowPosition);
    noiseWindow.setPosition({windowPosition.x + static_cast<int>(window.getSize().x) + 24,
                             windowPosition.y});

    return window.isOpen() && noiseWindow.isOpen();
}

// 把彩色原图image转成一张同尺寸的灰度图，原图供主窗口切换显示时使用
// 在RGBA像素副本上计算灰度，让RGB三个通道都等于灰度值，保留原来的Alpha
// 返回一张新的Image，之后每次调噪声参数都可以复用这张灰度图
Image MakeGrayscale(const Image &image)
{
    const auto [width, height] = image.getSize();
    const auto *source = image.getPixelsPtr();

    // 每个像素按R、G、B、A四个字节存储，整张图一共有width * height * 4个字节
    // vector的两个参数是复制的起点和终点，复制范围为[source, source + 字节数)
    // 终点指向最后一个字节的下一位，这个地址上的数据不参与复制
    // image_copy是原图的RGBA像素副本，接下来在这份副本上计算灰度
    std::vector<std::uint8_t> image_copy(source, source + std::size_t(width) * height * 4);

    // i指向当前像素的R，每次跳过一整组RGBA
    for (std::size_t i = 0; i < image_copy.size(); i += 4)
    {
        // 平均法用gray = (R + G + B) / 3，三个通道的权重相同
        // 加权法用gray = 0.299 * R + 0.587 * G + 0.114 * B，绿色分量权重最大
        // 这里用加权法，把权重乘以1000转成整数，除以1000前加500用来四舍五入
        const auto gray = static_cast<std::uint8_t>(
            (299u * image_copy[i] + 587u * image_copy[i + 1] + 114u * image_copy[i + 2] + 500u) / 1000u);
        image_copy[i] = image_copy[i + 1] = image_copy[i + 2] = gray; // 只修改RGB，保留Alpha
    }

    // Image的第一个参数给宽高，第二个参数给RGBA数组的首地址
    // SFML会把数组里的像素复制到新Image里，新图有自己的像素数据
    return Image(image.getSize(), image_copy.data());
}

// RenderTexture可以像窗口一样draw，但绘制出的像素存进纹理
// 数字图像处理实验四里，曾把原图像素乘以scale直接写到放大后的图上
// 放大两倍时，原图位置0、1、2分别写到了0、2、4，中间的1和3就空出来了
// 可以反过来遍历目标像素，从目标位置除以scale取回原图坐标
// 这里由SFML完成坐标映射和双线性插值，得到缩小后的像素，再读回Image供抖动使用
std::optional<Image> ShrinkImage(const Texture &original, Vector2u size)
{
    RenderTexture resized;
    if (!resized.resize(size))
    {
        std::cerr << "无法创建缩小图像的纹理\n";
        return std::nullopt;
    }
    // View覆盖完整的原图坐标范围，SFML把这个范围映射到较小的离屏纹理上
    resized.setView(View(FloatRect({0.f, 0.f}, Vector2f(original.getSize()))));
    resized.clear(Color::Transparent);
    resized.draw(Sprite(original), RenderStates(BlendNone));
    resized.display();
    return resized.getTexture().copyToImage();
}

// 启动或切图时计算居中的显示区域，准备抖动使用的灰度图
// current是正在显示的图片，先准备好新的纹理和View，成功后再一起替换
bool PrepareDitherImage(const RenderWindow &window, const Image &original, DitherImage &current)
{
    DitherImage staged;
    if (!staged.originalTexture.loadFromImage(original))
    {
        std::cerr << "准备原图纹理失败\n";
        return false;
    }

    const Vector2f windowSize(window.getSize());
    const Vector2f imageSize(original.getSize());
    // 宽和高各算一个能放进窗口的比例，取较小的那个，图片就能等比显示
    // 这个scale管整张图的显示尺寸，NoiseSettings.scale管参与抖动的像素怎样查噪声格
    const float scale = std::min(windowSize.x / imageSize.x, windowSize.y / imageSize.y);
    // viewport使用0到1的相对坐标，显示区域外的空白在两边平分
    const Vector2f viewportSize{
        std::clamp(imageSize.x * scale / windowSize.x, 1.f / windowSize.x, 1.f),
        std::clamp(imageSize.y * scale / windowSize.y, 1.f / windowSize.y, 1.f)};
    const Vector2f viewportPosition = (Vector2f{1.f, 1.f} - viewportSize) / 2.f;
    const FloatRect viewport(viewportPosition, viewportSize);
    staged.originalView = View(FloatRect({0.f, 0.f}, imageSize));
    staged.originalView.setViewport(viewport);

    // setSmooth(true)让SFML混合相邻像素的颜色，原图缩小显示和ShrinkImage都用这一设置
    staged.originalTexture.setSmooth(scale < 1.f);
    if (scale < 1.f)
    {
        // 先缩到viewport实际占用的整数像素尺寸，再转灰度并抖动
        // 生成的亮暗点最后按一个纹理像素对应一个窗口像素来显示，避免缩小时跳过网点
        const Vector2u displaySize(window.getViewport(staged.originalView).size);
        const auto resized = ShrinkImage(staged.originalTexture, displaySize);
        if (!resized)
            return false;
        staged.grayscale = MakeGrayscale(*resized);
    }
    else
        // 原尺寸或放大显示时，按原图尺寸抖动，画到窗口时用最近邻放大已有的亮暗点
        staged.grayscale = MakeGrayscale(original);

    // 两张纹理共用同一个窗口绘制区域，各自用自己的像素尺寸建立View
    const auto ditherSize = staged.grayscale.getSize();
    if (!staged.ditherTexture.resize(ditherSize))
    {
        std::cerr << "准备抖动纹理失败\n";
        return false;
    }
    staged.ditherView = View(FloatRect({0.f, 0.f}, Vector2f(ditherSize)));
    staged.ditherView.setViewport(viewport);
    current = std::move(staged);
    return true;
}

// 生成side行、side列的白噪声矩阵，noise[y][x]是第y行第x列的阈值
// 每格都用generator均匀抽取一个0到255的整数
// generator按引用传入，重新生成矩阵时从同一个随机数序列继续取值
NoiseMatrix GenerateWhiteNoise(unsigned int side, std::mt19937 &generator)
{
    std::uniform_int_distribution<int> randomGray(0, 255);
    NoiseMatrix noise(side, std::vector<std::uint8_t>(side));

    for (auto &row : noise)
        for (auto &value : row)
            value = static_cast<std::uint8_t>(randomGray(generator));

    return noise;
}

// 空洞与簇算法维护一张0/1点阵和一张密度表，两者都用y * side + x访问
struct BlueNoisePattern
{
    std::vector<std::uint8_t> points; // 1表示有点，0表示空格
    std::vector<double> density;      // 每格保存当前所有点对这一格的高斯贡献之和
};

// 预先算好每种相对位置的高斯权重，sigma = 1.5来自论文的示例
// 每个方向都走平铺后的最短距离，比如边长为5时偏移3的实际距离为2
// 每行存两遍，以便跨过右边界时还能连续读取side个权重
std::vector<double> MakeWrappedGaussian(unsigned int side)
{
    constexpr double sigma = 1.5;
    const std::size_t stride = 2 * std::size_t(side);
    std::vector<double> weights(stride * side);
    for (unsigned int y = 0; y < side; ++y)
    {
        const double dy = std::min(y, side - y);
        for (unsigned int x = 0; x < side; ++x)
        {
            const double dx = std::min(x, side - x);
            const double weight = std::exp(-(dx * dx + dy * dy) / (2 * sigma * sigma));
            weights[y * stride + x] = weights[y * stride + x + side] = weight;
        }
    }
    return weights;
}

// 在index处增删一个点，并更新整张密度表中这个点的贡献
// 从该点的循环相对坐标开始查高斯表，其余点的贡献已经保存在密度里
void SetBlueNoisePoint(BlueNoisePattern &pattern, std::size_t index, bool occupied,
                       unsigned int side, const std::vector<double> &weights)
{
    pattern.points[index] = occupied;
    const double sign = occupied ? 1.0 : -1.0;
    const std::size_t stride = 2 * std::size_t(side);
    const std::size_t kernelX = (side - index % side) % side;
    std::size_t kernelY = (side - index / side) % side;
    for (unsigned int y = 0; y < side; ++y)
    {
        auto *densityRow = pattern.density.data() + std::size_t(y) * side;
        const auto *weightRow = weights.data() + kernelY * stride + kernelX;
        for (unsigned int x = 0; x < side; ++x)
            densityRow[x] += sign * weightRow[x];

        if (++kernelY == side)
            kernelY = 0;
    }
}

// cluster为true时，在有点的格子里找密度最大的位置
// cluster为false时，在空格里找密度最小的位置。调用方保证有可选的格子
std::size_t FindBlueNoiseCell(const BlueNoisePattern &pattern, bool cluster)
{
    const double direction = cluster ? 1.0 : -1.0;
    double bestScore = -std::numeric_limits<double>::infinity();
    std::size_t bestCell = 0;
    for (std::size_t cell = 0; cell < pattern.points.size(); ++cell)
    {
        if (pattern.points[cell] != cluster)
            continue;

        const double score = direction * pattern.density[cell];
        if (score > bestScore)
        {
            bestScore = score;
            bestCell = cell;
        }
    }
    return bestCell;
}

// 用Ulichney的空洞与簇算法生成可循环平铺的方形阈值矩阵
// 先把随机0/1点阵里的点挪匀，再从这张点阵出发给每一格排出唯一的排名
// 最后把排名量化成0到255，和白噪声共用同样的阈值范围
NoiseMatrix GenerateBlueNoise(unsigned int side, std::mt19937 &generator)
{
    if (side < 2)
        return NoiseMatrix(side, std::vector<std::uint8_t>(side, 128));

    const std::size_t cellCount = std::size_t(side) * side;
    const std::size_t seedCount = std::max<std::size_t>(1, cellCount / 10);
    const auto weights = MakeWrappedGaussian(side);
    BlueNoisePattern pattern{std::vector<std::uint8_t>(cellCount), std::vector<double>(cellCount)};

    // 打乱格子下标，选约10%的格子当初始点，每个下标只出现一次
    std::vector<std::size_t> order(cellCount);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::shuffle(order.begin(), order.end(), generator);
    for (std::size_t i = 0; i < seedCount; ++i)
        SetBlueNoisePoint(pattern, order[i], true, side, weights);

    // 先移除最挤的点，再用更新后的密度找空洞
    // 原位置已是最低密度时就把点放回。容差避免浮点误差让等密度的点反复移动
    constexpr double densityTolerance = 1e-10;
    while (true)
    {
        const auto cluster = FindBlueNoiseCell(pattern, true);
        SetBlueNoisePoint(pattern, cluster, false, side, weights);
        const auto voidCell = FindBlueNoiseCell(pattern, false);
        if (pattern.density[cluster] <= pattern.density[voidCell] + densityTolerance)
        {
            SetBlueNoisePoint(pattern, cluster, true, side, weights);
            break;
        }
        SetBlueNoisePoint(pattern, voidCell, true, side, weights);
    }

    // 低排名用点阵副本，从最挤的位置逐个删点，依次写入seedCount-1到0
    std::vector<std::size_t> ranks(cellCount);
    auto thinning = pattern;
    for (std::size_t rank = seedCount; rank > 0; --rank)
    {
        const auto cluster = FindBlueNoiseCell(thinning, true);
        ranks[cluster] = rank - 1;
        SetBlueNoisePoint(thinning, cluster, false, side, weights);
    }

    // 其余排名从原点阵逐个填空。过半后论文找最挤的0
    // 平铺下高斯权重总和处处相同，0的密度等于权重总和减去1的密度
    // 因此找0的最大密度仍然等价于在空格里找1的最小密度
    for (std::size_t rank = seedCount; rank < cellCount; ++rank)
    {
        const auto voidCell = FindBlueNoiseCell(pattern, false);
        ranks[voidCell] = rank;
        SetBlueNoisePoint(pattern, voidCell, true, side, weights);
    }

    NoiseMatrix noise(side, std::vector<std::uint8_t>(side));
    for (unsigned int y = 0; y < side; ++y)
    {
        for (unsigned int x = 0; x < side; ++x)
        {
            const auto rank = ranks[std::size_t(y) * side + x];
            // 取每个排名区间的中点，再分到256个灰度档位
            noise[y][x] = static_cast<std::uint8_t>((rank * 256 + 128) / cellCount);
        }
    }
    return noise;
}

// 扫描当前尺寸目录中的PNG。路径相对于Code Runner的运行目录
// 按文件名排序，统一确定从哪张开始和按R切换的顺序
std::vector<std::filesystem::path> FindBlueNoiseFiles(unsigned int side)
{
    const auto dimension = std::to_string(side);
    const auto directory = std::filesystem::path("blue-noise") / (dimension + "x" + dimension);
    std::vector<std::filesystem::path> paths;
    std::error_code error;
    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator entry(directory, error);
         !error && entry != end; entry.increment(error))
    {
        auto extension = entry->path().extension().u8string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".png" && entry->is_regular_file(error))
            paths.push_back(entry->path());
    }

    if (error)
    {
        std::cerr << "读取蓝噪声目录失败：" << directory.u8string() << '\n';
        return {};
    }
    if (paths.empty())
        std::cerr << "蓝噪声目录里没有PNG：" << directory.u8string() << '\n';

    std::sort(paths.begin(), paths.end());
    return paths;
}

// 读取离线生成的灰度PNG，从R通道取出每格的阈值
// 根据当前选择的边长检查图片大小，成功后再替换正在使用的矩阵
bool LoadBlueNoise(const std::filesystem::path &path, unsigned int side, NoiseMatrix &noise)
{
    Image image;
    if (!LoadImg(path, image))
        return false;

    const auto [width, height] = image.getSize();
    if (width != side || height != side)
    {
        std::cerr << "蓝噪声图的尺寸应为" << side << 'x' << side << "：" << path.u8string() << '\n';
        return false;
    }

    NoiseMatrix loaded(height, std::vector<std::uint8_t>(width));
    for (unsigned int y = 0; y < height; ++y)
        for (unsigned int x = 0; x < width; ++x)
            loaded[y][x] = image.getPixel({x, y}).r;

    noise = std::move(loaded);
    return true;
}

// 根据边长生成蓝噪声或读取预生成图。进入新的尺寸目录时从第一张开始
// 同尺寸按R时和切换测试图一样，取下一个下标，走到末尾后用取模回到0
bool RefreshBlueNoise(unsigned int side, std::mt19937 &generator, NoiseMatrix &noise, BlueNoiseFiles &files)
{
    if (side < minPrecomputedNoiseSide)
    {
        noise = GenerateBlueNoise(side, generator);
        files = {};
        return true;
    }

    if (noise.size() == side && !files.paths.empty())
    {
        const auto nextIndex = (files.index + 1) % files.paths.size();
        if (!LoadBlueNoise(files.paths[nextIndex], side, noise))
            return false;
        files.index = nextIndex;
        return true;
    }

    auto paths = FindBlueNoiseFiles(side);
    if (paths.empty() || !LoadBlueNoise(paths.front(), side, noise))
        return false;
    files = {std::move(paths), 0};
    return true;
}

// 为横轴或纵轴预先建立查找表，coordinates[i]是抖动输入图像中位置i对应的噪声下标
// length是抖动输入图像这一轴的长度，side是噪声方块的边长
// scale表示一个噪声格占几个抖动输入像素，offset是以这些像素为单位的平移量
// 用取模实现重复平铺，让缩放和平移后的格号都落回0到side-1
std::vector<unsigned int> MapNoiseAxis(unsigned int length, unsigned int side, float scale, int offset)
{
    std::vector<unsigned int> coordinates(length);

    // 直接平铺时，输入像素坐标对噪声边长取模即可
    if (scale == 1.f && offset == 0)
    {
        for (unsigned int pixel = 0; pixel < length; ++pixel)
            coordinates[pixel] = pixel % side;

        return coordinates;
    }

    for (unsigned int pixel = 0; pixel < length; ++pixel)
    {
        // pixel是无符号整数，先转成double，减去offset后就能保留负数
        // 噪声往右移时，左边的输入像素可能落到噪声第0格的左边
        const double shiftedPixel = static_cast<double>(pixel) - offset;

        // 跟缩放图像一样，从目标位置反查来源时要除以scale
        // 噪声阈值按格子存，用floor找到落在哪一格，再取那一格的阈值
        // 比如offset=0、scale=2时，输入坐标0和1都会查到噪声的第0格
        const auto noisePixel = static_cast<std::int64_t>(std::floor(shiftedPixel / scale));

        // 取模让噪声图重复平铺。若余数为负，加一个边长就能绕回方块内
        // 边长为3时，每一块噪声的下标0、1、2分别对应A、B、C
        // 噪声格号          -3  -2  -1 | 0  1  2 | 3
        // C++余数            0  -2  -1 | 0  1  2 | 0
        // 修正后下标         0   1   2 | 0  1  2 | 0
        // 对应噪声格         A   B   C | A  B  C | A
        // 比如scale=2、offset=1时，x=0算出格号-1，修正后取到左边上一块的C
        auto noiseIndex = noisePixel % side;
        if (noiseIndex < 0)
            noiseIndex += side;

        coordinates[pixel] = static_cast<unsigned int>(noiseIndex);
    }

    return coordinates;
}

// 用settings中的缩放和平移，把灰度图grayscale上的每个像素映射到噪声矩阵noise
// 比较输入像素的灰度与噪声阈值，从palette中选择亮色或暗色，保留像素的Alpha
// 白噪声和蓝噪声共用这套计算，调用方传入对应矩阵并将RGBA结果上传到纹理
void Dither_noise(const Image &grayscale, const NoiseMatrix &noise,
                  const NoiseSettings &settings, const DitherPalette &palette,
                  std::vector<std::uint8_t> &output)
{
    const auto [width, height] = grayscale.getSize();
    // 提前算好缩放和平移后的坐标，内层循环只需要查表
    const auto noiseX = MapNoiseAxis(width, settings.side, settings.scale, settings.offset.x);
    const auto noiseY = MapNoiseAxis(height, settings.side, settings.scale, settings.offset.y);
    const auto *pixels = grayscale.getPixelsPtr();
    output.resize(std::size_t(width) * height * 4);

    std::size_t index = 0;
    for (unsigned int y = 0; y < height; ++y)
    {
        const auto &noiseRow = noise[noiseY[y]];
        for (unsigned int x = 0; x < width; ++x)
        {
            // 用噪声图上的灰度做阈值，输入灰度大于阈值时选亮色，否则选暗色
            const std::uint8_t threshold = noiseRow[noiseX[x]];
            const Color &color = pixels[index] > threshold ? palette.light : palette.dark;
            output[index] = color.r;
            output[index + 1] = color.g;
            output[index + 2] = color.b;
            output[index + 3] = pixels[index + 3]; // 输出沿用原图的透明度
            index += 4;
        }
    }
}

// 创建并排阈值预览，左边是白噪声，右边是蓝噪声
// 两张图共用坐标映射。缩放为1、平移为0时各显示一整张生成的矩阵
Image MakeNoisePreview(const NoiseMatrix &whiteNoise, const NoiseMatrix &blueNoise, const NoiseSettings &settings)
{
    const auto side = settings.side;
    const auto noiseX = MapNoiseAxis(side, side, settings.scale, settings.offset.x);
    const auto noiseY = MapNoiseAxis(side, side, settings.scale, settings.offset.y);
    const unsigned int blueStart = side + side / 16;
    Image preview({blueStart + side, side}, Color(28, 28, 28));

    for (unsigned int y = 0; y < side; ++y)
    {
        for (unsigned int x = 0; x < side; ++x)
        {
            const auto white = whiteNoise[noiseY[y]][noiseX[x]];
            const auto blue = blueNoise[noiseY[y]][noiseX[x]];
            preview.setPixel({x, y}, Color(white, white, white));
            preview.setPixel({blueStart + x, y}, Color(blue, blue, blue));
        }
    }

    return preview;
}

// 读取两个窗口的关闭和按键事件，用当前设置初始化结果，再按事件顺序修改结果中的副本
// 例如先按Home再按右方向键，会先把平移归零，再向右移动8像素
// 主循环拿到结果后应用新设置，并执行Q切图和R更新噪声的请求
InputActions HandleInput(RenderWindow &window, RenderWindow &noiseWindow,
                         const NoiseSettings &currentSettings, DisplayMode displayMode)
{
    InputActions inputActions{currentSettings, displayMode};
    // 两个窗口用同一套按键逻辑，所以焦点在哪边都可以调参数
    for (auto *currentWindow : {&window, &noiseWindow})
    {
        while (const auto event = currentWindow->pollEvent())
        {
            if (event->is<Event::Closed>())
            {
                currentWindow->close();
                break;
            }

            // 用Q的松开事件记录一次换图请求，统一在两个窗口的事件处理完后执行
            // getIf取到松开事件后，再用scancode确认松开的是Q键
            if (const auto *released = event->getIf<Event::KeyReleased>();
                released && released->scancode == Keyboard::Scancode::Q)
            {
                inputActions.switchImage = true;
                continue;
            }

            const auto *key = event->getIf<Event::KeyPressed>();
            if (!key)
                continue;

            switch (key->scancode)
            {
            case Keyboard::Scancode::Num1:
                inputActions.displayMode = DisplayMode::Original;
                break;
            case Keyboard::Scancode::Num3:
                inputActions.displayMode = DisplayMode::WhiteNoise;
                break;
            case Keyboard::Scancode::Num4:
                inputActions.displayMode = DisplayMode::BlueNoise;
                break;
            // 主键盘和小键盘的加减键都可以缩放
            case Keyboard::Scancode::Equal:
            case Keyboard::Scancode::NumpadPlus:
                inputActions.settings.scale = std::min(16.f, inputActions.settings.scale * 1.25f);
                break;
            case Keyboard::Scancode::Hyphen:
            case Keyboard::Scancode::NumpadMinus:
                inputActions.settings.scale = std::max(0.25f, inputActions.settings.scale / 1.25f);
                break;
            // 方向键每次平移8个抖动输入像素
            case Keyboard::Scancode::Left:
                inputActions.settings.offset.x -= 8;
                break;
            case Keyboard::Scancode::Right:
                inputActions.settings.offset.x += 8;
                break;
            case Keyboard::Scancode::Up:
                inputActions.settings.offset.y -= 8;
                break;
            case Keyboard::Scancode::Down:
                inputActions.settings.offset.y += 8;
                break;
            case Keyboard::Scancode::LBracket:
                inputActions.settings.side = std::max(16u, inputActions.settings.side / 2);
                break;
            case Keyboard::Scancode::RBracket:
                inputActions.settings.side = std::min(maxNoiseSide, inputActions.settings.side * 2);
                break;
            case Keyboard::Scancode::R:
                inputActions.refreshNoise = true;
                break;
            case Keyboard::Scancode::Home:
                inputActions.settings.scale = 1.f;
                inputActions.settings.offset = {};
                break;
            default:
                break;
            }
        }
    }

    return inputActions;
}

// 按图片列表顺序加载下一张测试图，成功后更新Sprite的纹理范围、视图和标题
// 如果读取或创建纹理失败，保留当前图片和下标，返回false
bool SwitchToNextImage(RenderWindow &window, DitherImage &image, std::size_t &imageIndex,
                       Sprite &original, Sprite &ditherSprite)
{
    // 图片下标走到列表末尾后用取模回到0
    const auto nextIndex = (imageIndex + 1) % imageSources.size();
    const auto &[path, title] = imageSources[nextIndex];
    Image nextImage;
    if (!LoadImg(path, nextImage) || !PrepareDitherImage(window, nextImage, image))
        return false;

    imageIndex = nextIndex;
    // 新图尺寸可能不同，setTexture的第二个参数传true，让Sprite取新纹理的完整范围
    original.setTexture(image.originalTexture, true);
    ditherSprite.setTexture(image.ditherTexture, true);
    window.setTitle(title);
    return true;
}

// 用两个噪声矩阵和同一套映射参数刷新右侧预览，尺寸变化时一起更新Sprite和View
// 标题栏显示尺寸、映射参数和预生成图的序号，创建纹理失败时返回false
bool UpdateNoisePreview(RenderWindow &noiseWindow, Texture &noiseTexture, Sprite &noiseSprite,
                        const NoiseMatrix &whiteNoise, const NoiseMatrix &blueNoise,
                        const NoiseSettings &settings, const BlueNoiseFiles &blueNoiseFiles)
{
    const auto preview = MakeNoisePreview(whiteNoise, blueNoise, settings);
    const auto previewSize = preview.getSize();
    if (noiseTexture.getSize() != previewSize)
    {
        if (!noiseTexture.resize(previewSize))
        {
            std::cerr << "创建噪声预览纹理失败\n";
            return false;
        }

        noiseSprite.setTexture(noiseTexture, true);
        noiseWindow.setView(View(FloatRect({0.f, 0.f}, Vector2f(previewSize))));
    }

    noiseTexture.update(preview);
    std::ostringstream title;
    title << "White (left) | Blue (right) | " << settings.side << 'x' << settings.side
          << " | " << std::fixed << std::setprecision(2) << settings.scale << "x"
          << " | offset " << settings.offset.x << ", " << settings.offset.y;
    if (!blueNoiseFiles.paths.empty())
        title << " | File " << blueNoiseFiles.index + 1 << '/' << blueNoiseFiles.paths.size();
    noiseWindow.setTitle(title.str());
    return true;
}

// 逐帧处理输入，按需要更新抖动结果和噪声预览，最后绘制两个窗口
// 任一窗口关闭时正常退出，噪声预览纹理创建失败时返回false
bool Mainloop(RenderWindow &window, RenderWindow &noiseWindow, DitherImage &image, const DitherPalette &palette)
{
    std::cout << "Q 切换测试图 | 1 原图，3 白噪声抖动，4 蓝噪声抖动\n"
                 "预览左边是白噪声，右边是蓝噪声 | +/- 缩放 | 方向键平移 | [ ] 噪声尺寸\n"
                 "R 更新噪声，边长达到 " << minPrecomputedNoiseSide
              << " 时蓝噪声切换下一张文件 | Home 重置缩放和平移\n";

    Texture noiseTexture;
    Sprite original(image.originalTexture);
    Sprite noiseSprite(noiseTexture);
    Sprite ditherSprite(image.ditherTexture);
    std::vector<std::uint8_t> output;
    std::size_t imageIndex = 0; // main里先加载imageSources的第0张图

    NoiseSettings settings;
    // random_device提供种子，mt19937之后就从同一个序列继续取随机数
    std::mt19937 generator(std::random_device{}());
    NoiseMatrix whiteNoise;
    NoiseMatrix blueNoise;
    BlueNoiseFiles blueNoiseFiles;
    DisplayMode displayMode = DisplayMode::WhiteNoise; // 启动时显示白噪声抖动

    while (window.isOpen() && noiseWindow.isOpen())
    {
        const auto inputActions = HandleInput(window, noiseWindow, settings, displayMode);
        if (!window.isOpen() || !noiseWindow.isOpen())
            break;

        // 应用新设置前先比较缩放和平移，决定是否需要重新计算阈值映射
        const bool noiseMappingChanged = settings.scale != inputActions.settings.scale ||
                                         settings.offset != inputActions.settings.offset;
        const bool displayModeChanged = displayMode != inputActions.displayMode;
        settings = inputActions.settings;
        displayMode = inputActions.displayMode;

        const bool imageChanged =
            inputActions.switchImage && SwitchToNextImage(window, image, imageIndex, original, ditherSprite);
        bool noiseRefreshed = false;
        if (inputActions.refreshNoise || whiteNoise.size() != settings.side)
        {
            noiseRefreshed = RefreshBlueNoise(settings.side, generator, blueNoise, blueNoiseFiles);
            if (noiseRefreshed)
                whiteNoise = GenerateWhiteNoise(settings.side, generator);
            else if (whiteNoise.empty())
                return false;
            else
                settings.side = static_cast<unsigned int>(whiteNoise.size()); // 读取失败时继续用上一次的矩阵
        }

        // 两种模式共用一张结果纹理。切图、换模式或调整噪声后，用当前选中的矩阵重新计算
        // 显示原图时只更新右侧预览，切回抖动时会重新填入结果纹理
        const bool noiseChanged = noiseRefreshed || noiseMappingChanged;
        const bool showOriginal = displayMode == DisplayMode::Original;
        if (!showOriginal && (imageChanged || noiseChanged || displayModeChanged))
        {
            const auto &noise = displayMode == DisplayMode::BlueNoise ? blueNoise : whiteNoise;
            Dither_noise(image.grayscale, noise, settings, palette, output);
            image.ditherTexture.update(output.data());
        }

        if (noiseChanged && !UpdateNoisePreview(noiseWindow, noiseTexture, noiseSprite,
                                                whiteNoise, blueNoise, settings, blueNoiseFiles))
            return false;

        window.clear();
        // 原图和抖动图的纹理尺寸可能不同，根据显示模式选择对应的View
        window.setView(showOriginal ? image.originalView : image.ditherView);
        window.draw(showOriginal ? original : ditherSprite);
        window.display();

        noiseWindow.clear();
        noiseWindow.draw(noiseSprite);
        noiseWindow.display();
    }

    return true;
}
