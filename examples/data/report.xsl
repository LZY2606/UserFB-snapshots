<?xml version="1.0" encoding="UTF-8"?>
<?xml-stylesheet href="base.css" type="text/css"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">
  <xsl:param name="limit" select="10"/>
  <xsl:template match="row[@n > 41]" mode="m0">
    <xsl:if test="count(item) > 7">
      <td class='beta' title="string-length(@name) > 3">alpha beta price price region price delta count &#x636E; &quot;</td>
      <xsl:value-of select="@alpha[. > 14]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 286 and @stock &gt; 0">
      <td class='order' title="not(@status = 'closed') and @qty > 0">&apos;</td>
      <xsl:value-of select="@count[. > 11]"/><br/>
    </xsl:if>
    <!-- total count delta item beta region -->
    <xsl:apply-templates select="row[@n > 9]" mode="m0"/>
    <a href="{concat($base, '?q=delta&amp;n=0')}">&#x5B58; &#10; &quot; 计警报统格</a>
  </xsl:template>
  <xsl:template match="row[@n > 10]" mode="m1">
    <xsl:if test="string-length(@name) > 3">
      <td class='limit' title="not(@status = 'closed') and @qty > 0">gamma status item gamma stock price alpha</td>
      <xsl:value-of select="@count[. > 4]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='item' title="$limit > position()">&#169; &#128512; &amp; count total count stock order &#x77E5;</td>
      <xsl:value-of select="@item[. > 1]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 182 and @stock &gt; 0">
      <td class='total' title="count(item) > 2">&#8364; &#x5E93;</td>
      <xsl:value-of select="@price[. > 31]"/><br/>
    </xsl:if>
    <!-- stock price region order gamma price -->
    <xsl:apply-templates select="row[@n > 6]" mode="m1"/>
    <a href="{concat($base, '?q=item&amp;n=1')}"> a > b  gamma delta count total gamma order order alpha gamma price region 告报退核通知表</a>
  </xsl:template>
  <xsl:template match="row[@n > 6]" mode="m2">
    <xsl:if test="$limit > position()">
      <td class='price' title="$limit > position()">delta stock total alpha beta alpha total gamma &gt; &#x4E2D;</td>
      <xsl:value-of select="@delta[. > 39]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='order' title="string-length(@name) > 3">stock stock stock order beta gamma beta limit 货报警退数价  a > b  &lt;</td>
      <xsl:value-of select="@limit[. > 34]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='order' title="string-length(@name) > 3">户统格款 &apos; 核计计统价 &#10; &#x683C;</td>
      <xsl:value-of select="@delta[. > 33]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='alpha' title="string-length(@name) > 3">stock status limit item item beta stock delta item delta &apos; &#10;</td>
      <xsl:value-of select="@count[. > 22]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 6]" mode="m2"/>
    <a href="{concat($base, '?q=status&amp;n=2')}">&lt; 中计表库发库表</a>
  </xsl:template>
  <xsl:template match="row[@n > 10]" mode="m3">
    <xsl:if test="count(item) > 3">
      <td class='gamma' title="@a > @b or @c >= 2">&#x6838;  a > b </td>
      <xsl:value-of select="@count[. > 22]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='gamma' title="@a > @b or @c >= 2">&lt;</td>
      <xsl:value-of select="@price[. > 12]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 4]" mode="m3"/>
    <a href="{concat($base, '?q=region&amp;n=3')}">&#128512; gamma alpha limit item stock count total</a>
  </xsl:template>
  <xsl:template match="row[@n > 66]" mode="m4">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='gamma' title="count(item) > 9">&#9; gamma gamma stock &#x5FC3; &gt;</td>
      <xsl:value-of select="@count[. > 33]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='status' title="not(@status = 'closed') and @qty > 0">alpha status beta region stock</td>
      <xsl:value-of select="@region[. > 1]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='total' title="not(@status = 'closed') and @qty > 0">&#x53D1; &quot;</td>
      <xsl:value-of select="@region[. > 15]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='region' title="$limit > position()">发用中知格存中价 &#x8BA1;</td>
      <xsl:value-of select="@beta[. > 49]"/><br/>
    </xsl:if>
    <!-- limit count count item gamma order -->
    <xsl:apply-templates select="row[@n > 3]" mode="m4"/>
    <a href="{concat($base, '?q=limit&amp;n=4')}">警知格警报存退库用</a>
  </xsl:template>
  <xsl:template match="row[@n > 53]" mode="m5">
    <xsl:if test="count(item) > 6">
      <td class='limit' title="string-length(@name) > 3">&amp; 退中心计格心 alpha status gamma order status count order price gamma region region total &gt;</td>
      <xsl:value-of select="@beta[. > 17]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='gamma' title="count(item) > 7"> a > b  &#x8BA1; beta order beta stock</td>
      <xsl:value-of select="@alpha[. > 21]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 9]" mode="m5"/>
    <a href="{concat($base, '?q=gamma&amp;n=5')}">&lt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 14]" mode="m6">
    <xsl:if test="@price > 26 and @stock &gt; 0">
      <td class='delta' title="string-length(@name) > 3">&#128512; 订户计数  a > b  limit &lt;</td>
      <xsl:value-of select="@region[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='beta' title="$limit > position()">&#10;  a > b  格用价报表 &#x5E93;  a > b </td>
      <xsl:value-of select="@alpha[. > 8]"/><br/>
    </xsl:if>
    <!-- count limit order price gamma alpha -->
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 8]" mode="m6"/>
    <a href="{concat($base, '?q=count&amp;n=6')}">&gt; gamma order stock item region item delta alpha order</a>
  </xsl:template>
  <xsl:template match="row[@n > 27]" mode="m7">
    <xsl:if test="string-length(@name) > 3">
      <td class='price' title="string-length(@name) > 3">&#x683C; &amp; gamma price &quot; count delta beta total region</td>
      <xsl:value-of select="@status[. > 9]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='limit' title="string-length(@name) > 3">&#x636E; &#9; &#x8868; &#x9000; count</td>
      <xsl:value-of select="@total[. > 45]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 4">
      <td class='alpha' title="string-length(@name) > 3">款据通数通款知格货</td>
      <xsl:value-of select="@order[. > 0]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 8]" mode="m7"/>
    <a href="{concat($base, '?q=beta&amp;n=7')}">order status beta order delta limit status delta stock price beta stock count order status alpha &#x901A; item order count &#x5355;</a>
  </xsl:template>
  <xsl:template match="row[@n > 79]" mode="m8">
    <xsl:if test="count(item) > 1">
      <td class='stock' title="@a > @b or @c >= 2">&#x77E5;</td>
      <xsl:value-of select="@stock[. > 18]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='stock' title="count(item) > 8">stock alpha region stock  a > b  中审中告表 &gt;</td>
      <xsl:value-of select="@gamma[. > 38]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m8"/>
    <a href="{concat($base, '?q=delta&amp;n=8')}">&nbsp; &amp; count stock price order limit gamma price item 用数用</a>
  </xsl:template>
  <xsl:template match="row[@n > 96]" mode="m9">
    <xsl:if test="@price > 62 and @stock &gt; 0">
      <td class='limit' title="@a > @b or @c >= 2">price price  a > b  &gt;</td>
      <xsl:value-of select="@price[. > 48]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 5">
      <td class='order' title="@a > @b or @c >= 2">&#x544A; price region item delta status 数计统通库款款价</td>
      <xsl:value-of select="@limit[. > 5]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='price' title="@price > 315 and @stock &gt; 0">&apos; price item order order order limit limit count order stock region count</td>
      <xsl:value-of select="@price[. > 7]"/><br/>
    </xsl:if>
    <!-- gamma beta delta region status stock -->
    <xsl:apply-templates select="row[@n > 5]" mode="m9"/>
    <a href="{concat($base, '?q=status&amp;n=9')}">格中警用款 item order status total limit &nbsp;</a>
  </xsl:template>
  <xsl:template match="row[@n > 49]" mode="m10">
    <xsl:if test="$limit > position()">
      <td class='order' title="count(item) > 6">gamma count region region count status &nbsp; delta price price count stock 数告据存报统</td>
      <xsl:value-of select="@status[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 8">
      <td class='price' title="$limit > position()">delta gamma limit limit &#x7EDF; &nbsp;</td>
      <xsl:value-of select="@beta[. > 35]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 1 and @stock &gt; 0">
      <td class='delta' title="@a > @b or @c >= 2"> a > b  &#x9000; &#x62A5;</td>
      <xsl:value-of select="@status[. > 7]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='region' title="string-length(@name) > 3">&#169; stock order item count delta</td>
      <xsl:value-of select="@stock[. > 33]"/><br/>
    </xsl:if>
    <!-- delta alpha price limit count order -->
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <?trace step="10" note="x > y"?>
    <xsl:apply-templates select="row[@n > 6]" mode="m10"/>
    <a href="{concat($base, '?q=beta&amp;n=10')}">item delta stock alpha limit item limit 价数计单表退中价 &lt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 39]" mode="m11">
    <xsl:if test="@price > 239 and @stock &gt; 0">
      <td class='order' title="not(@status = 'closed') and @qty > 0">&#x683C; &amp;  a > b  alpha delta alpha total gamma price alpha</td>
      <xsl:value-of select="@limit[. > 3]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='limit' title="count(item) > 6"> a > b </td>
      <xsl:value-of select="@item[. > 12]"/><br/>
    </xsl:if>
    <!-- region limit stock alpha order count -->
    <xsl:apply-templates select="row[@n > 5]" mode="m11"/>
    <a href="{concat($base, '?q=stock&amp;n=11')}">order beta 款统价</a>
  </xsl:template>
  <xsl:template match="row[@n > 48]" mode="m12">
    <xsl:if test="$limit > position()">
      <td class='beta' title="$limit > position()">价用户表货数通存格 &#10;</td>
      <xsl:value-of select="@alpha[. > 24]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 1">
      <td class='status' title="@price > 132 and @stock &gt; 0">&nbsp;</td>
      <xsl:value-of select="@item[. > 23]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='alpha' title="@a > @b or @c >= 2"> a > b  alpha delta status price status order price stock gamma stock</td>
      <xsl:value-of select="@gamma[. > 0]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m12"/>
    <a href="{concat($base, '?q=total&amp;n=12')}">发户计计核中退 delta price beta</a>
  </xsl:template>
  <xsl:template match="row[@n > 83]" mode="m13">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='item' title="count(item) > 3">delta beta</td>
      <xsl:value-of select="@price[. > 31]"/><br/>
    </xsl:if>
    <?trace step="13" note="x > y"?>
    <xsl:apply-templates select="row[@n > 2]" mode="m13"/>
    <a href="{concat($base, '?q=price&amp;n=13')}">&#x77E5; status order item order limit order delta 格格告单</a>
  </xsl:template>
  <xsl:template match="row[@n > 74]" mode="m14">
    <xsl:if test="$limit > position()">
      <td class='order' title="not(@status = 'closed') and @qty > 0">&#x5FC3; &#x636E;</td>
      <xsl:value-of select="@beta[. > 0]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 453 and @stock &gt; 0">
      <td class='stock' title="string-length(@name) > 3">total total delta beta 发核订统</td>
      <xsl:value-of select="@status[. > 42]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 9]" mode="m14"/>
    <a href="{concat($base, '?q=item&amp;n=14')}">gamma alpha delta order alpha total &#x4EF7;</a>
  </xsl:template>
  <xsl:template match="row[@n > 1]" mode="m15">
    <xsl:if test="string-length(@name) > 3">
      <td class='gamma' title="@price > 40 and @stock &gt; 0">&#9;</td>
      <xsl:value-of select="@stock[. > 4]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='count' title="@a > @b or @c >= 2">price limit order 知单存据单表 &gt; 统计 库表库价数</td>
      <xsl:value-of select="@price[. > 10]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 7">
      <td class='price' title="@price > 236 and @stock &gt; 0">count status price limit region gamma gamma item order</td>
      <xsl:value-of select="@gamma[. > 33]"/><br/>
    </xsl:if>
    <!-- beta beta price stock status status -->
    <xsl:apply-templates select="row[@n > 4]" mode="m15"/>
    <a href="{concat($base, '?q=gamma&amp;n=15')}"> a > b </a>
  </xsl:template>
  <xsl:template match="row[@n > 61]" mode="m16">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='price' title="@a > @b or @c >= 2">&#x8B66; &#x683C; &#x6838; &#10; alpha price region gamma</td>
      <xsl:value-of select="@price[. > 22]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 77 and @stock &gt; 0">
      <td class='limit' title="not(@status = 'closed') and @qty > 0">&#x7528;</td>
      <xsl:value-of select="@beta[. > 24]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='status' title="$limit > position()">&quot; 发退发警数数核  a > b </td>
      <xsl:value-of select="@stock[. > 15]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m16"/>
    <a href="{concat($base, '?q=status&amp;n=16')}">告户存 退退知据据通告中表 据统退 &nbsp;</a>
  </xsl:template>
  <xsl:template match="row[@n > 83]" mode="m17">
    <xsl:if test="count(item) > 1">
      <td class='total' title="@price > 100 and @stock &gt; 0">count status limit  a > b  total status order gamma item total gamma order region stock delta total order total</td>
      <xsl:value-of select="@region[. > 15]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 6">
      <td class='delta' title="@price > 207 and @stock &gt; 0">&#x5E93; beta status region alpha count &nbsp;</td>
      <xsl:value-of select="@stock[. > 35]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 4]" mode="m17"/>
    <a href="{concat($base, '?q=region&amp;n=17')}">&#x6237; total gamma item item status beta 核表据单 &#128512;</a>
  </xsl:template>
  <xsl:template match="row[@n > 39]" mode="m18">
    <xsl:if test="count(item) > 1">
      <td class='delta' title="not(@status = 'closed') and @qty > 0">据告货格核通据 total 退户款 total gamma delta item total</td>
      <xsl:value-of select="@stock[. > 10]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 8 and @stock &gt; 0">
      <td class='limit' title="count(item) > 3">&#x77E5;</td>
      <xsl:value-of select="@status[. > 17]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='alpha' title="not(@status = 'closed') and @qty > 0">&apos; 格警数据据款数库警 status</td>
      <xsl:value-of select="@beta[. > 0]"/><br/>
    </xsl:if>
    <?trace step="18" note="x > y"?>
    <xsl:apply-templates select="row[@n > 6]" mode="m18"/>
    <a href="{concat($base, '?q=delta&amp;n=18')}">&#x9000; &#x5B58; &#8364; &amp; 表计</a>
  </xsl:template>
  <xsl:template match="row[@n > 61]" mode="m19">
    <xsl:if test="$limit > position()">
      <td class='limit' title="@a > @b or @c >= 2">order delta &#x5FC3; 报据订通款知 单通价中退数</td>
      <xsl:value-of select="@gamma[. > 16]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m19"/>
    <a href="{concat($base, '?q=limit&amp;n=19')}">item total delta price count limit count &#9; &apos;</a>
  </xsl:template>
  <xsl:template match="row[@n > 89]" mode="m20">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='delta' title="@price > 405 and @stock &gt; 0">&#x4E2D; &lt; beta item gamma limit</td>
      <xsl:value-of select="@alpha[. > 1]"/><br/>
    </xsl:if>
    <!-- limit count count alpha limit beta -->
    <?trace step="20" note="x > y"?>
    <xsl:apply-templates select="row[@n > 9]" mode="m20"/>
    <a href="{concat($base, '?q=status&amp;n=20')}">status limit  a > b  delta beta alpha alpha</a>
  </xsl:template>
  <xsl:template match="row[@n > 96]" mode="m21">
    <xsl:if test="count(item) > 5">
      <td class='gamma' title="@a > @b or @c >= 2">price order alpha item order order item status total region stock order</td>
      <xsl:value-of select="@total[. > 47]"/><br/>
    </xsl:if>
    <!-- price alpha price region status beta -->
    <xsl:apply-templates select="row[@n > 8]" mode="m21"/>
    <a href="{concat($base, '?q=total&amp;n=21')}">&#x4E2D; &gt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 21]" mode="m22">
    <xsl:if test="@price > 269 and @stock &gt; 0">
      <td class='order' title="string-length(@name) > 3">stock total item  a > b  &apos;  a > b </td>
      <xsl:value-of select="@order[. > 13]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 256 and @stock &gt; 0">
      <td class='beta' title="@a > @b or @c >= 2">&#128512; 库表中存通数户价 款退警库通格发告 &apos; &#x6237;</td>
      <xsl:value-of select="@total[. > 20]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='count' title="string-length(@name) > 3">&gt; &lt;</td>
      <xsl:value-of select="@item[. > 29]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 260 and @stock &gt; 0">
      <td class='order' title="@a > @b or @c >= 2">delta limit item &#x6237; delta order limit beta gamma count gamma gamma status order limit order price count beta</td>
      <xsl:value-of select="@order[. > 13]"/><br/>
    </xsl:if>
    <?trace step="22" note="x > y"?>
    <xsl:apply-templates select="row[@n > 6]" mode="m22"/>
    <a href="{concat($base, '?q=limit&amp;n=22')}">&gt; &lt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 32]" mode="m23">
    <xsl:if test="@price > 380 and @stock &gt; 0">
      <td class='price' title="@price > 434 and @stock &gt; 0">&nbsp; &#x901A; item order count limit beta price delta &#8364; stock stock alpha total price region count</td>
      <xsl:value-of select="@count[. > 11]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 6">
      <td class='price' title="count(item) > 8">gamma limit status delta</td>
      <xsl:value-of select="@region[. > 22]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='stock' title="@a > @b or @c >= 2">&gt; &quot; &#x53D1; price region status</td>
      <xsl:value-of select="@beta[. > 46]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 6">
      <td class='order' title="$limit > position()">price count limit count item total order</td>
      <xsl:value-of select="@beta[. > 14]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 3]" mode="m23"/>
    <a href="{concat($base, '?q=status&amp;n=23')}">&lt; status status &#x8D27; &#x8868;</a>
  </xsl:template>
  <xsl:template match="row[@n > 28]" mode="m24">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='status' title="string-length(@name) > 3">&#x7EDF; &#128512; &#8364; count order price count gamma stock alpha &#128512;</td>
      <xsl:value-of select="@item[. > 15]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='stock' title="@a > @b or @c >= 2">&#x6237;</td>
      <xsl:value-of select="@gamma[. > 19]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 5]" mode="m24"/>
    <a href="{concat($base, '?q=status&amp;n=24')}">&gt; &#x6570;</a>
  </xsl:template>
  <xsl:template match="row[@n > 84]" mode="m25">
    <xsl:if test="count(item) > 4">
      <td class='count' title="not(@status = 'closed') and @qty > 0">&lt;</td>
      <xsl:value-of select="@gamma[. > 49]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 6]" mode="m25"/>
    <a href="{concat($base, '?q=status&amp;n=25')}">count region &#128512; region beta limit stock &#x5FC3; &gt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 53]" mode="m26">
    <xsl:if test="$limit > position()">
      <td class='region' title="$limit > position()">&#x683C; &apos;</td>
      <xsl:value-of select="@total[. > 47]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='stock' title="string-length(@name) > 3">知中警通户通通数 count &#x7528; &#169;</td>
      <xsl:value-of select="@region[. > 30]"/><br/>
    </xsl:if>
    <?trace step="26" note="x > y"?>
    <xsl:apply-templates select="row[@n > 6]" mode="m26"/>
    <a href="{concat($base, '?q=count&amp;n=26')}">用货统退款统价 price order region alpha order order</a>
  </xsl:template>
  <xsl:template match="row[@n > 45]" mode="m27">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='order' title="@price > 177 and @stock &gt; 0">&#128512; gamma total count beta status  a > b  款审据库单心数据</td>
      <xsl:value-of select="@delta[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='region' title="@price > 316 and @stock &gt; 0">&nbsp; count &#x901A; &#169; &#x636E;</td>
      <xsl:value-of select="@price[. > 49]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='alpha' title="@price > 447 and @stock &gt; 0">&gt; &nbsp; item</td>
      <xsl:value-of select="@alpha[. > 27]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='region' title="count(item) > 1">&quot; 知库 &lt; &quot;</td>
      <xsl:value-of select="@region[. > 6]"/><br/>
    </xsl:if>
    <!-- stock delta gamma count alpha price -->
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 1]" mode="m27"/>
    <a href="{concat($base, '?q=beta&amp;n=27')}">&nbsp; order</a>
  </xsl:template>
  <xsl:template match="row[@n > 92]" mode="m28">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='gamma' title="@a > @b or @c >= 2">&#x4E2D; stock count order alpha limit alpha alpha alpha</td>
      <xsl:value-of select="@alpha[. > 41]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='order' title="$limit > position()">total limit stock stock count gamma item count stock price status status stock order status &#128512; total</td>
      <xsl:value-of select="@count[. > 45]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 0]" mode="m28"/>
    <a href="{concat($base, '?q=gamma&amp;n=28')}">&#9; 库库知库核 &#8364; &#128512; &#x7528;</a>
  </xsl:template>
  <xsl:template match="row[@n > 33]" mode="m29">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='status' title="@price > 148 and @stock &gt; 0">item region beta region region stock status price order total alpha count 订审统数计 款计户 &#8364;</td>
      <xsl:value-of select="@price[. > 37]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='region' title="not(@status = 'closed') and @qty > 0">delta beta gamma status &#x6237; &gt; 格据货户 &nbsp;</td>
      <xsl:value-of select="@item[. > 40]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 8">
      <td class='gamma' title="count(item) > 6">beta total total delta order status order price beta  a > b </td>
      <xsl:value-of select="@status[. > 37]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 0]" mode="m29"/>
    <a href="{concat($base, '?q=item&amp;n=29')}"> a > b  据据</a>
  </xsl:template>
  <xsl:template match="row[@n > 71]" mode="m30">
    <xsl:if test="count(item) > 8">
      <td class='total' title="count(item) > 7">count beta count region</td>
      <xsl:value-of select="@price[. > 11]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 436 and @stock &gt; 0">
      <td class='item' title="@price > 370 and @stock &gt; 0">item alpha region alpha alpha alpha beta gamma item status alpha delta count</td>
      <xsl:value-of select="@limit[. > 19]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='beta' title="string-length(@name) > 3">货库警发格计告 &nbsp; &nbsp;</td>
      <xsl:value-of select="@stock[. > 45]"/><br/>
    </xsl:if>
    <?trace step="30" note="x > y"?>
    <xsl:apply-templates select="row[@n > 3]" mode="m30"/>
    <a href="{concat($base, '?q=beta&amp;n=30')}">&nbsp; &nbsp; beta price alpha count beta stock item item &#10; gamma item delta limit alpha gamma</a>
  </xsl:template>
  <xsl:template match="row[@n > 91]" mode="m31">
    <xsl:if test="@price > 456 and @stock &gt; 0">
      <td class='stock' title="$limit > position()">order &gt; 订货心用 &quot;</td>
      <xsl:value-of select="@beta[. > 9]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='status' title="$limit > position()">item price order delta  a > b  price gamma alpha limit order</td>
      <xsl:value-of select="@gamma[. > 40]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='item' title="$limit > position()">&#9;</td>
      <xsl:value-of select="@order[. > 11]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 6">
      <td class='price' title="not(@status = 'closed') and @qty > 0">region status delta &#x4EF7;</td>
      <xsl:value-of select="@total[. > 5]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 4]" mode="m31"/>
    <a href="{concat($base, '?q=gamma&amp;n=31')}">total order delta alpha limit alpha region status item item order</a>
  </xsl:template>
  <xsl:template match="row[@n > 81]" mode="m32">
    <xsl:if test="$limit > position()">
      <td class='status' title="@a > @b or @c >= 2">alpha gamma limit item total total &nbsp; 退中心户报格用统报</td>
      <xsl:value-of select="@price[. > 36]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 1">
      <td class='limit' title="not(@status = 'closed') and @qty > 0">&apos;</td>
      <xsl:value-of select="@gamma[. > 1]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 4">
      <td class='delta' title="count(item) > 3">alpha order alpha total count &apos;</td>
      <xsl:value-of select="@delta[. > 44]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='beta' title="string-length(@name) > 3">&apos;</td>
      <xsl:value-of select="@region[. > 48]"/><br/>
    </xsl:if>
    <!-- beta beta price gamma region total -->
    <xsl:apply-templates select="row[@n > 9]" mode="m32"/>
    <a href="{concat($base, '?q=stock&amp;n=32')}">count 核核退据库据统户 用报存审计  a > b </a>
  </xsl:template>
  <xsl:template match="row[@n > 41]" mode="m33">
    <xsl:if test="string-length(@name) > 3">
      <td class='region' title="@a > @b or @c >= 2">count count alpha item beta region gamma delta region count alpha delta gamma price  a > b </td>
      <xsl:value-of select="@status[. > 29]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 1">
      <td class='alpha' title="@a > @b or @c >= 2">total region alpha 单心 心据核退 &nbsp;</td>
      <xsl:value-of select="@beta[. > 29]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 478 and @stock &gt; 0">
      <td class='stock' title="@price > 262 and @stock &gt; 0">&nbsp; &gt; limit region</td>
      <xsl:value-of select="@order[. > 29]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='delta' title="string-length(@name) > 3">&nbsp; 货单数格用格价退款 数户警格用款用货 order alpha status alpha</td>
      <xsl:value-of select="@gamma[. > 35]"/><br/>
    </xsl:if>
    <!-- item stock count alpha region price -->
    <xsl:apply-templates select="row[@n > 1]" mode="m33"/>
    <a href="{concat($base, '?q=region&amp;n=33')}"> a > b  &#x544A;</a>
  </xsl:template>
  <xsl:template match="row[@n > 53]" mode="m34">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='delta' title="not(@status = 'closed') and @qty > 0">&#x8868;</td>
      <xsl:value-of select="@status[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='limit' title="count(item) > 3">货库审</td>
      <xsl:value-of select="@gamma[. > 26]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='total' title="$limit > position()">order item price region region total 数计表货库发单 status gamma price total price &amp;</td>
      <xsl:value-of select="@item[. > 20]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m34"/>
    <a href="{concat($base, '?q=delta&amp;n=34')}">&nbsp;  a > b  total stock order region status 退退表知存库发户</a>
  </xsl:template>
  <xsl:template match="row[@n > 5]" mode="m35">
    <xsl:if test="count(item) > 8">
      <td class='count' title="@price > 269 and @stock &gt; 0">通款审告价存货库</td>
      <xsl:value-of select="@stock[. > 49]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='limit' title="string-length(@name) > 3">单退警 limit item region price count region delta region delta price</td>
      <xsl:value-of select="@gamma[. > 3]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='count' title="$limit > position()">&#128512;</td>
      <xsl:value-of select="@limit[. > 44]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 1]" mode="m35"/>
    <a href="{concat($base, '?q=total&amp;n=35')}">&#x4EF7;</a>
  </xsl:template>
  <xsl:template match="row[@n > 22]" mode="m36">
    <xsl:if test="string-length(@name) > 3">
      <td class='count' title="@price > 264 and @stock &gt; 0">gamma gamma &apos; beta gamma  a > b  &quot;</td>
      <xsl:value-of select="@total[. > 27]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 1">
      <td class='count' title="@a > @b or @c >= 2">据订通心 &nbsp;</td>
      <xsl:value-of select="@total[. > 4]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='total' title="count(item) > 7">&nbsp; &amp;</td>
      <xsl:value-of select="@stock[. > 3]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 128 and @stock &gt; 0">
      <td class='alpha' title="not(@status = 'closed') and @qty > 0">单存核订货中格知库 &#x5BA1;</td>
      <xsl:value-of select="@delta[. > 26]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 3]" mode="m36"/>
    <a href="{concat($base, '?q=beta&amp;n=36')}">gamma alpha order price region item beta 用库通中心存户款</a>
  </xsl:template>
  <xsl:template match="row[@n > 31]" mode="m37">
    <xsl:if test="string-length(@name) > 3">
      <td class='item' title="count(item) > 4">&#x7528; &#8364; &#x4E2D;</td>
      <xsl:value-of select="@delta[. > 17]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 428 and @stock &gt; 0">
      <td class='region' title="@price > 240 and @stock &gt; 0">表库库通审 region delta delta stock count gamma limit order</td>
      <xsl:value-of select="@total[. > 28]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 274 and @stock &gt; 0">
      <td class='price' title="@price > 109 and @stock &gt; 0">&#x4E2D;</td>
      <xsl:value-of select="@region[. > 17]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='limit' title="count(item) > 3">&#x62A5; item delta count beta status region status order delta beta &#x4E2D;</td>
      <xsl:value-of select="@delta[. > 18]"/><br/>
    </xsl:if>
    <!-- limit price order item price stock -->
    <xsl:apply-templates select="row[@n > 2]" mode="m37"/>
    <a href="{concat($base, '?q=order&amp;n=37')}">price alpha count limit limit stock item count beta gamma order beta order</a>
  </xsl:template>
  <xsl:template match="row[@n > 77]" mode="m38">
    <xsl:if test="count(item) > 1">
      <td class='total' title="@price > 221 and @stock &gt; 0">region 审格审货 &#x8BA2;</td>
      <xsl:value-of select="@price[. > 42]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 6">
      <td class='beta' title="count(item) > 5">&#x636E;  a > b  &#x636E; &#8364; &#128512;</td>
      <xsl:value-of select="@limit[. > 5]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 9]" mode="m38"/>
    <a href="{concat($base, '?q=delta&amp;n=38')}">&gt;  a > b  报退表报通通发</a>
  </xsl:template>
  <xsl:template match="row[@n > 65]" mode="m39">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='region' title="@price > 251 and @stock &gt; 0"> a > b </td>
      <xsl:value-of select="@status[. > 35]"/><br/>
    </xsl:if>
    <!-- region gamma status count delta region -->
    <xsl:apply-templates select="row[@n > 2]" mode="m39"/>
    <a href="{concat($base, '?q=item&amp;n=39')}">通单告告知 &#x77E5; &lt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 0]" mode="m40">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='item' title="@a > @b or @c >= 2">&lt; 款存统</td>
      <xsl:value-of select="@gamma[. > 43]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='status' title="@price > 426 and @stock &gt; 0">&#x6570;</td>
      <xsl:value-of select="@item[. > 31]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 4">
      <td class='order' title="count(item) > 5">警用发 &gt; alpha alpha</td>
      <xsl:value-of select="@stock[. > 48]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='limit' title="not(@status = 'closed') and @qty > 0">price stock delta status region item alpha item &nbsp; &#x901A;</td>
      <xsl:value-of select="@total[. > 46]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m40"/>
    <a href="{concat($base, '?q=limit&amp;n=40')}">gamma order item gamma count region count</a>
  </xsl:template>
  <xsl:template match="row[@n > 21]" mode="m41">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='item' title="@a > @b or @c >= 2">告款户订格据据 alpha delta stock price stock limit gamma  a > b </td>
      <xsl:value-of select="@total[. > 37]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 2]" mode="m41"/>
    <a href="{concat($base, '?q=stock&amp;n=41')}">stock &lt; &#x6570; gamma order beta count alpha region limit</a>
  </xsl:template>
  <xsl:template match="row[@n > 53]" mode="m42">
    <xsl:if test="count(item) > 2">
      <td class='count' title="@a > @b or @c >= 2">发计 &gt;</td>
      <xsl:value-of select="@total[. > 12]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='item' title="$limit > position()">&nbsp; &nbsp;  a > b   a > b  &#x8BA1;</td>
      <xsl:value-of select="@status[. > 3]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='order' title="string-length(@name) > 3">&#x544A; region count alpha delta delta count &#x62A5; region total price item region delta</td>
      <xsl:value-of select="@total[. > 28]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <?trace step="42" note="x > y"?>
    <xsl:apply-templates select="row[@n > 3]" mode="m42"/>
    <a href="{concat($base, '?q=region&amp;n=42')}">count beta delta region count</a>
  </xsl:template>
  <xsl:template match="row[@n > 32]" mode="m43">
    <xsl:if test="$limit > position()">
      <td class='delta' title="@a > @b or @c >= 2">&#x5BA1;</td>
      <xsl:value-of select="@total[. > 5]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 7">
      <td class='status' title="not(@status = 'closed') and @qty > 0">&amp; &#x8868; &quot; &#10; &lt;</td>
      <xsl:value-of select="@total[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='status' title="@price > 208 and @stock &gt; 0">报核</td>
      <xsl:value-of select="@delta[. > 29]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='gamma' title="count(item) > 7"> a > b  limit item status status limit count alpha order region limit region item limit stock beta item region item status total</td>
      <xsl:value-of select="@beta[. > 2]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 3]" mode="m43"/>
    <a href="{concat($base, '?q=limit&amp;n=43')}">beta status alpha stock beta beta status order count count price gamma total &nbsp; &gt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 56]" mode="m44">
    <xsl:if test="@price > 176 and @stock &gt; 0">
      <td class='stock' title="count(item) > 9">stock gamma limit stock price delta total</td>
      <xsl:value-of select="@region[. > 4]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m44"/>
    <a href="{concat($base, '?q=total&amp;n=44')}">item limit stock 库户用数用审货用格 total alpha count gamma limit count gamma order 退订户 &apos;</a>
  </xsl:template>
  <xsl:template match="row[@n > 74]" mode="m45">
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='status' title="@price > 447 and @stock &gt; 0">&#x901A; status status delta status gamma &#x5355;  a > b </td>
      <xsl:value-of select="@item[. > 47]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='delta' title="not(@status = 'closed') and @qty > 0">知用计货退户格 &#128512; alpha count stock price 警审中告单表</td>
      <xsl:value-of select="@order[. > 16]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m45"/>
    <a href="{concat($base, '?q=beta&amp;n=45')}">&amp; &gt;</a>
  </xsl:template>
  <xsl:template match="row[@n > 74]" mode="m46">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='price' title="$limit > position()">&nbsp; region alpha status gamma count delta</td>
      <xsl:value-of select="@alpha[. > 25]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='order' title="count(item) > 9">gamma &#x4E2D;</td>
      <xsl:value-of select="@beta[. > 36]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 369 and @stock &gt; 0">
      <td class='alpha' title="not(@status = 'closed') and @qty > 0">&#x6570;</td>
      <xsl:value-of select="@delta[. > 20]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 6]" mode="m46"/>
    <a href="{concat($base, '?q=total&amp;n=46')}">status alpha beta count total item status &apos; 数数用审通用据存核</a>
  </xsl:template>
  <xsl:template match="row[@n > 90]" mode="m47">
    <xsl:if test="count(item) > 3">
      <td class='gamma' title="not(@status = 'closed') and @qty > 0">存户款知审款告</td>
      <xsl:value-of select="@count[. > 38]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='total' title="@a > @b or @c >= 2">&#128512; &#x6B3E;  a > b  &gt;</td>
      <xsl:value-of select="@item[. > 33]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='gamma' title="not(@status = 'closed') and @qty > 0">gamma count delta price status beta  a > b  &#x5FC3; region status gamma order</td>
      <xsl:value-of select="@total[. > 23]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 2]" mode="m47"/>
    <a href="{concat($base, '?q=region&amp;n=47')}">发货价通户</a>
  </xsl:template>
  <xsl:template match="row[@n > 49]" mode="m48">
    <xsl:if test="count(item) > 4">
      <td class='beta' title="@a > @b or @c >= 2">&#x6237; price price count count delta alpha order delta delta item delta item status price &#x5355;</td>
      <xsl:value-of select="@stock[. > 13]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='status' title="string-length(@name) > 3">stock &nbsp; count total total stock delta total</td>
      <xsl:value-of select="@alpha[. > 50]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='item' title="$limit > position()">单知数计 gamma</td>
      <xsl:value-of select="@order[. > 9]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='beta' title="@a > @b or @c >= 2">count count limit price item alpha &lt; &#169; total price limit beta</td>
      <xsl:value-of select="@limit[. > 1]"/><br/>
    </xsl:if>
    <!-- item beta beta beta stock gamma -->
    <?trace step="48" note="x > y"?>
    <xsl:apply-templates select="row[@n > 3]" mode="m48"/>
    <a href="{concat($base, '?q=count&amp;n=48')}">region item &#169; 格表中订报 order beta alpha delta region order alpha item limit alpha count</a>
  </xsl:template>
  <xsl:template match="row[@n > 58]" mode="m49">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='price' title="$limit > position()">&quot;  a > b  存计告通数格核退</td>
      <xsl:value-of select="@order[. > 44]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 124 and @stock &gt; 0">
      <td class='count' title="not(@status = 'closed') and @qty > 0">&nbsp;</td>
      <xsl:value-of select="@alpha[. > 25]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='count' title="@a > @b or @c >= 2">&apos; region item total region price delta count status &#x5E93;</td>
      <xsl:value-of select="@item[. > 45]"/><br/>
    </xsl:if>
    <!-- region order total count count item -->
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 3]" mode="m49"/>
    <a href="{concat($base, '?q=total&amp;n=49')}">limit item region total stock total delta gamma region delta region gamma item delta &#x544A;</a>
  </xsl:template>
  <xsl:template match="row[@n > 84]" mode="m50">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='alpha' title="string-length(@name) > 3">limit order price count status region region order stock &#x8BA2; 报心发通货表计警统</td>
      <xsl:value-of select="@region[. > 9]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 349 and @stock &gt; 0">
      <td class='item' title="@a > @b or @c >= 2">&#x9000; 订数款价数审订据</td>
      <xsl:value-of select="@total[. > 11]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='order' title="@price > 131 and @stock &gt; 0">&#169; &quot; &nbsp;</td>
      <xsl:value-of select="@delta[. > 8]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='total' title="count(item) > 6">报统 price count total status order item delta 核价报审 用中中统发</td>
      <xsl:value-of select="@price[. > 25]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 0]" mode="m50"/>
    <a href="{concat($base, '?q=beta&amp;n=50')}">&quot; &#x5B58; 警中发库货告退统数 &#x8868; count</a>
  </xsl:template>
  <xsl:template match="row[@n > 37]" mode="m51">
    <xsl:if test="$limit > position()">
      <td class='beta' title="count(item) > 2">&#169; &lt; &amp; &#8364; &#x8D27;</td>
      <xsl:value-of select="@alpha[. > 35]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='gamma' title="count(item) > 7">退数警款订 &amp;</td>
      <xsl:value-of select="@item[. > 24]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='region' title="$limit > position()">库计存款订</td>
      <xsl:value-of select="@order[. > 12]"/><br/>
    </xsl:if>
    <!-- delta region count item stock count -->
    <xsl:apply-templates select="row[@n > 5]" mode="m51"/>
    <a href="{concat($base, '?q=status&amp;n=51')}">limit 存审用 status stock order delta</a>
  </xsl:template>
  <xsl:template match="row[@n > 90]" mode="m52">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='stock' title="@price > 450 and @stock &gt; 0">alpha gamma</td>
      <xsl:value-of select="@beta[. > 38]"/><br/>
    </xsl:if>
    <xsl:if test="count(item) > 8">
      <td class='limit' title="@price > 378 and @stock &gt; 0">status delta region gamma gamma &#8364; &quot; alpha price</td>
      <xsl:value-of select="@delta[. > 42]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 6]" mode="m52"/>
    <a href="{concat($base, '?q=gamma&amp;n=52')}"> a > b </a>
  </xsl:template>
  <xsl:template match="row[@n > 17]" mode="m53">
    <xsl:if test="$limit > position()">
      <td class='order' title="not(@status = 'closed') and @qty > 0">&#x8868; item region delta gamma status &#x683C;</td>
      <xsl:value-of select="@price[. > 2]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 8]" mode="m53"/>
    <a href="{concat($base, '?q=limit&amp;n=53')}">limit gamma price</a>
  </xsl:template>
  <xsl:template match="row[@n > 42]" mode="m54">
    <xsl:if test="string-length(@name) > 3">
      <td class='beta' title="not(@status = 'closed') and @qty > 0">item alpha status status stock beta delta stock total total region status beta order status status delta total order alpha total &amp; 知单据警</td>
      <xsl:value-of select="@item[. > 22]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 247 and @stock &gt; 0">
      <td class='item' title="count(item) > 6">&#9; &apos; total price stock</td>
      <xsl:value-of select="@alpha[. > 2]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='beta' title="@a > @b or @c >= 2">中户表知表警户 item alpha</td>
      <xsl:value-of select="@count[. > 30]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='beta' title="@price > 451 and @stock &gt; 0">region region beta item stock</td>
      <xsl:value-of select="@delta[. > 10]"/><br/>
    </xsl:if>
    <xsl:text><![CDATA[a < b && c > d]]></xsl:text>
    <xsl:apply-templates select="row[@n > 3]" mode="m54"/>
    <a href="{concat($base, '?q=order&amp;n=54')}">&lt; &nbsp; &#x6B3E; &amp;</a>
  </xsl:template>
  <xsl:template match="row[@n > 1]" mode="m55">
    <xsl:if test="@a > @b or @c >= 2">
      <td class='total' title="@a > @b or @c >= 2">gamma order alpha 单审心</td>
      <xsl:value-of select="@beta[. > 42]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 8]" mode="m55"/>
    <a href="{concat($base, '?q=limit&amp;n=55')}">&#169;</a>
  </xsl:template>
  <xsl:template match="row[@n > 76]" mode="m56">
    <xsl:if test="@price > 22 and @stock &gt; 0">
      <td class='total' title="string-length(@name) > 3">total gamma alpha item price status price alpha gamma limit region count status gamma delta delta delta count</td>
      <xsl:value-of select="@item[. > 45]"/><br/>
    </xsl:if>
    <xsl:if test="$limit > position()">
      <td class='alpha' title="string-length(@name) > 3">&#169;</td>
      <xsl:value-of select="@delta[. > 40]"/><br/>
    </xsl:if>
    <xsl:if test="string-length(@name) > 3">
      <td class='status' title="@a > @b or @c >= 2">&quot; &#x8868; &gt;</td>
      <xsl:value-of select="@limit[. > 19]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 9]" mode="m56"/>
    <a href="{concat($base, '?q=gamma&amp;n=56')}">表审款通通心 status delta delta delta total &lt; &nbsp;</a>
  </xsl:template>
  <xsl:template match="row[@n > 73]" mode="m57">
    <xsl:if test="$limit > position()">
      <td class='status' title="$limit > position()"> a > b  count total price status order alpha 心计 &quot;</td>
      <xsl:value-of select="@total[. > 19]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m57"/>
    <a href="{concat($base, '?q=price&amp;n=57')}">&#x5355; 警报发存知款 &#169; price</a>
  </xsl:template>
  <xsl:template match="row[@n > 23]" mode="m58">
    <xsl:if test="@price > 171 and @stock &gt; 0">
      <td class='item' title="string-length(@name) > 3">&nbsp;  a > b  退计核价警库退 beta delta stock &gt;</td>
      <xsl:value-of select="@limit[. > 22]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='status' title="$limit > position()"> a > b  &nbsp;</td>
      <xsl:value-of select="@count[. > 26]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='item' title="string-length(@name) > 3">退计知据通货货户 &#x6570; region price</td>
      <xsl:value-of select="@stock[. > 19]"/><br/>
    </xsl:if>
    <xsl:if test="@price > 457 and @stock &gt; 0">
      <td class='limit' title="string-length(@name) > 3">gamma delta total total region gamma limit total count order count status price &quot;</td>
      <xsl:value-of select="@count[. > 5]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m58"/>
    <a href="{concat($base, '?q=limit&amp;n=58')}">据计款户告价退计据 count order alpha &quot;</a>
  </xsl:template>
  <xsl:template match="row[@n > 99]" mode="m59">
    <xsl:if test="string-length(@name) > 3">
      <td class='stock' title="string-length(@name) > 3">户库用库计货 total stock region price &#x7EDF; &nbsp;</td>
      <xsl:value-of select="@alpha[. > 9]"/><br/>
    </xsl:if>
    <xsl:if test="not(@status = 'closed') and @qty > 0">
      <td class='stock' title="@a > @b or @c >= 2">&#128512; 退计单通心订发统 item total item order delta &nbsp;</td>
      <xsl:value-of select="@region[. > 6]"/><br/>
    </xsl:if>
    <xsl:if test="@a > @b or @c >= 2">
      <td class='beta' title="@a > @b or @c >= 2"> a > b  &#x62A5;</td>
      <xsl:value-of select="@beta[. > 49]"/><br/>
    </xsl:if>
    <xsl:apply-templates select="row[@n > 5]" mode="m59"/>
    <a href="{concat($base, '?q=price&amp;n=59')}">&gt; 报告款表 &gt; count beta price beta region alpha</a>
  </xsl:template>
</xsl:stylesheet>
