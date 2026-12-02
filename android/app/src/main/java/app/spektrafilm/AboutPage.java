// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
package app.spektrafilm;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Local About and statement pages. External links open only after an explicit tap. */
@SuppressLint(
    "ViewConstructor") // Programmatic page with required host actions; never XML-inflated.
final class AboutPage extends LinearLayout {
  static final String PROJECT_URL = "https://github.com/softworker163/SpektraLens";
  static final String ENGINE_URL = "https://github.com/JamesQiu2005/SpektraLab";
  static final String AUTHOR_URL = "https://xhslink.cn/o/AIvtVWQhXyF";

  private final Activity activity;
  private final Runnable close, licenses, sponsor;
  private final TextView title;
  private final ScrollView overview, statement;
  private final FrameLayout overviewWrap, statementWrap;
  private UpdateBadge updateBadge;
  private boolean showingStatement;

  AboutPage(
      Activity activity,
      String version,
      Runnable sponsor,
      Runnable close,
      Runnable checkUpdates,
      Runnable licenses,
      Runnable diagnostics) {
    super(activity);
    this.activity = activity;
    this.close = close;
    this.licenses = licenses;
    this.sponsor = sponsor;
    setOrientation(VERTICAL);
    setBackgroundColor(AppStyle.BG);
    setAccessibilityPaneTitle("关于");
    setClickable(true);

    LinearLayout header = new LinearLayout(activity);
    header.setGravity(Gravity.CENTER_VERTICAL);
    header.setPadding(dp(16), dp(8), dp(16), dp(8));
    ImageButton back = AppStyle.iconButton(activity, R.drawable.ic_ui_back, "返回上一页", AppStyle.INK);
    back.setOnClickListener(v -> navigateBack());
    header.addView(back, new LayoutParams(dp(44), dp(44)));
    title = text("关于", AppStyle.TYPE_HEADING, AppStyle.INK);
    AppStyle.setTypeface(title, AppStyle.FONT_BOLD);
    title.setGravity(Gravity.CENTER);
    title.setAccessibilityHeading(true);
    header.addView(title, new LayoutParams(0, -2, 1));
    header.addView(new View(activity), new LayoutParams(dp(44), 1));
    addView(
        FoldableUi.wrapCenteredMaxWidth(activity, header, FoldableLayout::readingPageMaxDp),
        new LayoutParams(-1, -2));

    FrameLayout body = new FrameLayout(activity);
    addView(body, new LayoutParams(-1, 0, 1));
    overview = scroll();
    statement = scroll();
    buildOverview(version, checkUpdates, diagnostics);
    buildStatement();
    overviewWrap = AppStyle.wrapScrollFade(activity, overview, AppStyle.BG, 32, 28, false);
    statementWrap = AppStyle.wrapScrollFade(activity, statement, AppStyle.BG, 32, 28, false);
    body.addView(overviewWrap, new FrameLayout.LayoutParams(-1, -1));
    body.addView(statementWrap, new FrameLayout.LayoutParams(-1, -1));
    statementWrap.setVisibility(GONE);
  }

  void navigateBack() {
    if (showingStatement) {
      showingStatement = false;
      statementWrap.setVisibility(GONE);
      overviewWrap.setVisibility(VISIBLE);
      announcePage("关于");
    } else close.run();
  }

  void setUpdateAvailable(boolean available) {
    updateBadge.setAvailable(available);
  }

  private void openStatement() {
    showingStatement = true;
    overviewWrap.setVisibility(GONE);
    statementWrap.setVisibility(VISIBLE);
    statement.scrollTo(0, 0);
    announcePage("免责声明");
  }

  private void announcePage(String name) {
    title.setText(name);
    setAccessibilityPaneTitle(name);
  }

  private void buildOverview(String version, Runnable checkUpdates, Runnable diagnostics) {
    LinearLayout content = content(overview);
    LinearLayout identity = column();
    identity.setGravity(Gravity.CENTER_HORIZONTAL);
    identity.setPadding(dp(12), dp(24), dp(12), dp(12));

    FrameLayout iconBox = new FrameLayout(activity);
    iconBox.setBackground(AppStyle.shape(activity, AppStyle.SURFACE, 18f, true));
    iconBox.setClipToOutline(true);
    iconBox.setElevation(dp(8));
    ImageView icon = new ImageView(activity);
    // 自适应图标当普通图片绘制时不会套遮罩，会露出整块 108 dp 出血并让图形缩到 72/108。
    // 这里改用带圆角、已裁掉出血的 logo 资源，观感与桌面图标一致。
    icon.setImageResource(R.drawable.ic_spektra_film_s_logo);
    icon.setScaleType(ImageView.ScaleType.CENTER_CROP);
    icon.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    iconBox.addView(icon, new FrameLayout.LayoutParams(-1, -1));
    identity.addView(iconBox, new LayoutParams(dp(74), dp(74)));
    gap(identity, 18);
    TextView name = text(activity.getString(R.string.app_name), AppStyle.TYPE_BRAND, AppStyle.INK);
    AppStyle.setTypeface(name, AppStyle.FONT_SEMIBOLD);
    name.setLetterSpacing(-.035f);
    name.setGravity(Gravity.CENTER);
    identity.addView(name, new LayoutParams(-1, -2));
    gap(identity, 12);

    LinearLayout badges = new LinearLayout(activity);
    badges.setGravity(Gravity.CENTER);
    TextView versionBadge = badge("v" + version, AppStyle.GOLD, AppStyle.ACCENT_SOFT, true);
    AppStyle.setNumericTypeface(versionBadge);
    badges.addView(versionBadge, new LayoutParams(-2, -2));
    TextView licenseBadge = badge("GPL-3.0+", AppStyle.MUTED, AppStyle.CONTROL, false);
    AppStyle.action(licenseBadge, AppStyle.MUTED, AppStyle.CONTROL, AppStyle.R_SMALL);
    licenseBadge.setPadding(dp(12), dp(7), dp(12), dp(7));
    licenseBadge.setContentDescription("GPL-3.0-or-later，查看许可全文");
    licenseBadge.setOnClickListener(v -> licenses.run());
    LayoutParams licenseParams = new LayoutParams(-2, -2);
    licenseParams.leftMargin = dp(8);
    badges.addView(licenseBadge, licenseParams);
    identity.addView(badges, new LayoutParams(-1, -2));
    gap(identity, 18);

    TextView summary = text("随身的光谱胶片实验室\n本地显影 · 无账号 · 开源无广告", AppStyle.TYPE_TITLE, AppStyle.MUTED);
    summary.setGravity(Gravity.CENTER);
    summary.setLineSpacing(dp(6), 1);
    identity.addView(summary, new LayoutParams(-1, -2));
    gap(identity, 22);
    AdaptiveActionRow actions = new AdaptiveActionRow(activity, true, 10);
    actions.setTag("about.actions");
    TextView update =
        action("检查更新", AppStyle.ON_PRIMARY, AppStyle.PRIMARY);
    AppStyle.setTypeface(update, AppStyle.FONT_BOLD);
    update.setSingleLine(true);
    update.setOnClickListener(v -> checkUpdates.run());
    TextView sponsorAction = null;
    if (sponsor != null) {
      sponsorAction = action("赞助开发者", AppStyle.INK, AppStyle.CONTROL);
      sponsorAction.setTag("about.sponsor");
      sponsorAction.setContentDescription("自愿赞助 SpektraLens 开发者");
      sponsorAction.setOnClickListener(v -> sponsor.run());
    }

    update.setPadding(dp(16), dp(10), dp(16), dp(10));
    updateBadge = new UpdateBadge(update, "可更新", false);
    updateBadge.setTag("about.update");
    actions.addAction(updateBadge, update, 108);
    if (sponsorAction != null) {
      sponsorAction.setPadding(dp(16), dp(10), dp(16), dp(10));
      actions.addAction(sponsorAction, sponsorAction, 108);
    }
    identity.addView(actions, new LayoutParams(-1, -2));
    content.addView(identity, new LayoutParams(-1, -2));

    sectionLabel(content, "更多");
    LinearLayout links = card();
    linkRow(links, "项目地址", "github.com/softworker163/SpektraLens", () -> open(PROJECT_URL));
    divider(links);
    linkRow(links, "内核地址", "github.com/JamesQiu2005/SpektraLab", () -> open(ENGINE_URL));
    divider(links);
    linkRow(links, "作者小红书", "在小红书查看作者主页", () -> open(AUTHOR_URL));
    divider(links);
    linkRow(links, "免责声明", "使用说明、隐私与开源致谢", this::openStatement);
    content.addView(links, new LayoutParams(-1, -2));

    // There are no other direct contributors recorded in this repository. Upstream credits
    // remain in the statement and bundled licenses instead of inventing contributor entries.
    gap(content, 20);
    LinearLayout support = new LinearLayout(activity);
    support.setGravity(Gravity.CENTER);
    TextView licenseLink = action("许可全文", AppStyle.MUTED, android.graphics.Color.TRANSPARENT);
    licenseLink.setOnClickListener(v -> licenses.run());
    licenseLink.setPadding(dp(8), 0, dp(8), 0);
    support.addView(licenseLink, new LayoutParams(-2, dp(48)));
    TextView separator = text("·", AppStyle.TYPE_LABEL, AppStyle.MUTED);
    separator.setGravity(Gravity.CENTER);
    separator.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    support.addView(separator, new LayoutParams(dp(24), dp(48)));
    TextView diagnosticLink = action("处理诊断", AppStyle.MUTED, android.graphics.Color.TRANSPARENT);
    diagnosticLink.setOnClickListener(v -> diagnostics.run());
    diagnosticLink.setPadding(dp(8), 0, dp(8), 0);
    support.addView(diagnosticLink, new LayoutParams(-2, dp(48)));
    content.addView(support, new LayoutParams(-1, -2));
    gap(content, 4);
    TextView network =
        text("仅在应用更新时联网，照片始终留在本机", AppStyle.TYPE_LABEL, AppStyle.MUTED);
    network.setGravity(Gravity.CENTER);
    network.setLineSpacing(dp(4), 1);
    content.addView(network, new LayoutParams(-1, -2));
  }

  private void buildStatement() {
    LinearLayout content = content(statement);
    gap(content, 16);
    LinearLayout introduction = card();
    introduction.setPadding(dp(20), dp(20), dp(20), dp(20));
    TextView intro =
        paragraph("本页说明 SpektraLens 的用途、数据处理方式、开源来源与能力边界。" + "各组件的完整授权条件以「许可全文」中的原始文本为准。");
    introduction.addView(intro, new LayoutParams(-1, -2));
    content.addView(introduction, new LayoutParams(-1, -2));

    statementSection(
        content,
        1,
        "软件性质",
        "SpektraLens 是独立的 Android 本地照片编辑与光谱胶片模拟工具，基于 spektrafilm 模型和 SpektraLab 原生引擎，"
            + "使用 380–780 nm、5 nm 间隔的 81 波长数据进行计算。\n\n"
            + "本项目并非上游项目或胶片、相纸厂商的官方应用。胶片与相纸名称用于标识所模拟的材料，"
            + "不表示与相关品牌存在隶属、合作或背书关系。");
    statementSection(
        content,
        2,
        "本地处理与权限",
        "本软件无需账号，不上传照片，不收集设备标识或遥测数据。照片读取与显影在手机本地完成；"
            + "相册访问范围由你的系统授权决定，编辑记录保存在本机，导出的照片写入 Pictures / SpektraLens。\n\n"
            + "自愿赞助页只在本地展示随应用内置的微信赞赏码，不读取、保存或上传付款信息，也不校验或记录付款结果；"
            + "实际付款由微信处理，并受其账户与风控规则约束。\n\n"
            + "删除应用或清除应用数据可能移除本机编辑记录与导入副本，请自行保留原始照片和重要导出文件。");
    statementSection(
        content,
        3,
        "更新与外部链接",
        "打开应用时会在后台检查版本，也可手动检查更新。网络仅用于获取更新清单与下载更新包，"
            + "照片始终在本机处理。更新清单来自本项目的固定 GitHub Release 地址，"
            + "APK 通过 HTTPS 下载并在安装前校验 SHA-256；安装仍需系统授权和你的确认，不会静默安装。\n\n"
            + "项目地址、内核地址和作者主页通过系统浏览器或对应应用打开，外部服务的数据处理方式以其自身说明为准。");
    statementSection(
        content,
        4,
        "模拟效果与设备限制",
        "显影结果是基于模型的数字模拟，不保证与某一卷实体胶片、冲洗工艺、扫描仪或显示设备完全一致。"
            + "颗粒、光晕、片边与日期水印属于模拟或呈现效果，日期文字不作为拍摄时间的证明。\n\n"
            + "RAW 使用 LibRaw 解码；编辑预览最长边为 1024 像素，导出重新读取原文件，支持 sRGB JPEG、16 位 PNG 与 16 位 TIFF。"
            + "极大图和高强度效果仍受设备内存、GPU 与系统限制，无法保证所有设备的处理速度与稳定性。"
            + "当前未开放批量处理和专业输出色域，场景纬度映射未移植。");
    statementSection(
        content,
        5,
        "照片与使用责任",
        "你导入照片的权利不会因使用本软件而转让给本项目。请确认你有权编辑、使用和发布相关照片，"
            + "并尊重原作者署名、肖像、隐私及其他相关权利。\n\n"
            + "内置示例照片与第三方素材保留各自许可证；本软件的开源许可不替代这些素材的使用条件。"
            + "发布模拟结果前，建议核对画面、颜色、日期及导出内容，并备份重要文件。");
    statementSection(
        content,
        6,
        "开源来源与致谢",
        "原始模型与彩色配置：Andrea Volpato / spektrafilm（https://github.com/andreavolpato/spektrafilm）。\n"
            + "原生引擎：Hanze Qiu 与 SpektraLab 贡献者（https://github.com/JamesQiu2005/SpektraLab）。\n"
            + "黑白胶片、相纸与 CineStill alias 数据：Hanze Qiu / SpektraLab，根据厂家公开技术资料建立。\n"
            + "移动 GPU 参考：SAINTTaiYi / SpektraLab-Android v1.3.3j。\n"
            + "界面功能图标：Google Material Icons，Apache-2.0。\n"
            + "Android 客户端与 JNI：本项目移植。\n\n"
            + "程序代码使用 GPL-3.0-or-later；原始 spektrafilm 配置与 LUT 使用 CC BY-SA 4.0（仅作用于配置与 LUT 本身，你拍摄或导出的成品照片不受 CC BY-SA 4.0 约束）。"
            + "黑白产品数据保留 SpektraLab 原始来源说明；所有上游配置数据均未经修改。"
            + "LibRaw、SwiftShader、Vulkan、Material Icons 及其他依赖保留各自许可证和原作者声明。\n\n"
            + "内置示例照片由项目作者提供。"
            + "胶卷图标由 SpektraLens 根据各款型号独立绘制，不包含历史第三方 PNG 图标。"
            + "完整版权、署名、NOTICE、CITATION 与授权文本可在下方「许可全文」中查看。");
    statementSection(
        content,
        7,
        "担保与责任范围",
        "本软件依据适用的开源许可证按现状提供，不承诺其功能、模拟结果或兼容性适合某一特定用途。"
            + "在适用法律允许的范围内，担保与责任限制以相关许可证为准。"
            + "本说明不限制开源许可证授予的权利，也不排除法律规定不得排除的责任。");
    gap(content, 24);
    TextView fullLicense = action("查看许可全文", AppStyle.INK, AppStyle.CONTROL);
    fullLicense.setPadding(dp(24), dp(14), dp(24), dp(14));
    fullLicense.setOnClickListener(v -> licenses.run());
    content.addView(fullLicense, new LayoutParams(-1, -2));
  }

  private void statementSection(LinearLayout parent, int number, String heading, String body) {
    gap(parent, 24);
    LinearLayout row = new LinearLayout(activity);
    row.setGravity(Gravity.CENTER_VERTICAL);
    TextView count = text(String.format(java.util.Locale.ROOT, "%02d", number), AppStyle.TYPE_MICRO, AppStyle.GOLD);
    AppStyle.setNumericTypeface(count);
    AppStyle.setTypeface(count, AppStyle.FONT_BOLD);
    count.setGravity(Gravity.CENTER);
    count.setBackground(AppStyle.shape(activity, AppStyle.CONTROL, 7f, true));
    row.addView(count, new LayoutParams(dp(24), dp(24)));
    TextView label = text(heading, AppStyle.TYPE_HEADING, AppStyle.INK);
    AppStyle.setTypeface(label, AppStyle.FONT_BOLD);
    label.setAccessibilityHeading(true);
    LayoutParams labelParams = new LayoutParams(0, -2, 1);
    labelParams.leftMargin = dp(12);
    row.addView(label, labelParams);
    parent.addView(row, new LayoutParams(-1, -2));
    gap(parent, 14);
    parent.addView(paragraph(body), new LayoutParams(-1, -2));
  }

  private void open(String url) {
    try {
      activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
    } catch (android.content.ActivityNotFoundException error) {
      AppNotice.showLong(activity, "没有可打开此链接的应用");
    }
  }

  private ScrollView scroll() {
    ScrollView scroll = new ScrollView(activity);
    scroll.setFillViewport(true);
    scroll.setClipToPadding(false);
    scroll.setVerticalScrollBarEnabled(false);
    return scroll;
  }

  private LinearLayout content(ScrollView scroll) {
    // A centered column keeps both small phones and foldables/tablets readable.
    LinearLayout content = column();
    content.setPadding(dp(20), dp(8), dp(20), dp(32));
    FrameLayout centered =
        FoldableUi.wrapCenteredMaxWidth(
            activity,
            content,
            widthDp -> {
              int max = FoldableLayout.readingPageMaxDp(widthDp);
              return max > 0 ? max : 600;
            });
    scroll.addView(centered, new ScrollView.LayoutParams(-1, -2));
    return content;
  }

  private LinearLayout column() {
    LinearLayout layout = new LinearLayout(activity);
    layout.setOrientation(VERTICAL);
    return layout;
  }

  private LinearLayout card() {
    LinearLayout card = column();
    card.setBackground(AppStyle.shape(activity, AppStyle.SURFACE, AppStyle.R_MEDIUM, true));
    card.setClipToOutline(true);
    return card;
  }

  private void sectionLabel(LinearLayout parent, String name) {
    gap(parent, 18);
    TextView label = text(name, AppStyle.TYPE_MICRO, AppStyle.MUTED);
    AppStyle.setTypeface(label, AppStyle.FONT_BOLD);
    label.setAccessibilityHeading(true);
    label.setPadding(dp(4), 0, dp(4), dp(8));
    parent.addView(label, new LayoutParams(-1, -2));
  }

  private void linkRow(LinearLayout parent, String name, String detail, Runnable click) {
    LinearLayout row = new LinearLayout(activity);
    row.setGravity(Gravity.CENTER_VERTICAL);
    row.setPadding(dp(20), dp(17), dp(20), dp(17));
    row.setMinimumHeight(dp(76));
    row.setBackground(
        new android.graphics.drawable.RippleDrawable(
            android.content.res.ColorStateList.valueOf(AppStyle.RIPPLE),
            null,
            AppStyle.shape(activity, android.graphics.Color.WHITE, AppStyle.R_MEDIUM, false)));
    row.setFocusable(true);
    row.setOnClickListener(v -> click.run());
    LinearLayout copy = column();
    row.addView(copy, new LayoutParams(0, -2, 1));
    TextView label = text(name, AppStyle.TYPE_TITLE, AppStyle.INK);
    AppStyle.setTypeface(label, AppStyle.FONT_MEDIUM);
    label.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    copy.addView(label, new LayoutParams(-1, -2));
    gap(copy, 5);
    TextView subtitle = text(detail, AppStyle.TYPE_LABEL, AppStyle.MUTED);
    subtitle.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    copy.addView(subtitle, new LayoutParams(-1, -2));
    ImageView arrow = new ImageView(activity);
    arrow.setImageResource(R.drawable.ic_material_chevron_right);
    arrow.setImageTintList(android.content.res.ColorStateList.valueOf(AppStyle.MUTED));
    arrow.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    LayoutParams arrowParams = new LayoutParams(dp(20), dp(20));
    arrowParams.setMarginStart(dp(16));
    row.addView(arrow, arrowParams);
    row.setContentDescription(name + "，" + detail);
    parent.addView(row, new LayoutParams(-1, -2));
  }

  private void divider(LinearLayout parent) {
    View line = new View(activity);
    line.setBackgroundColor(AppStyle.DIVIDER);
    LayoutParams params = new LayoutParams(-1, dp(1));
    params.leftMargin = params.rightMargin = dp(20);
    parent.addView(line, params);
  }

  private TextView badge(String label, int color, int fill, boolean accentBorder) {
    TextView view = text(label, AppStyle.TYPE_LABEL, color);
    view.setPadding(dp(12), dp(7), dp(12), dp(7));
    android.graphics.drawable.GradientDrawable bg =
        AppStyle.shape(activity, fill, AppStyle.R_SMALL, !accentBorder);
    if (accentBorder) bg.setStroke(Math.max(1, dp(1)), AppStyle.ACCENT_BORDER);
    view.setBackground(bg);
    return view;
  }

  private TextView action(String label, int color, int fill) {
    TextView view = text(label, AppStyle.TYPE_TITLE, color);
    view.setGravity(Gravity.CENTER);
    view.setMinHeight(dp(44));
    AppStyle.pillAction(view, color, fill);
    view.setPadding(dp(16), dp(10), dp(16), dp(10));
    return view;
  }

  private TextView paragraph(String value) {
    TextView view = text(value, AppStyle.TYPE_TITLE, AppStyle.MUTED);
    view.setLineSpacing(dp(7), 1);
    return view;
  }

  private TextView text(String value, int size, int color) {
    TextView view = new TextView(activity);
    view.setText(value);
    view.setTextSize(size);
    view.setTextColor(color);
    view.setIncludeFontPadding(false);
    AppStyle.setTypeface(view, AppStyle.FONT_REGULAR);
    return view;
  }

  private void gap(LinearLayout parent, int height) {
    parent.addView(new View(activity), new LayoutParams(1, dp(height)));
  }

  private int dp(int value) {
    return AppStyle.dp(activity, value);
  }
}
