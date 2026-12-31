# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""A stand-in for the two services that deploy/dns/route53 talks to: the metadata service of an EC2 instance (IMDSv2)
and Route 53, on ports of 127.0.0.1. It holds zones and records in memory, checks each signature by making it again,
and answers wrongly when it is told to. Written from AWS's documentation, not from the program. Standard library only."""
import collections, hashlib, hmac, http.server, json, re, threading, time, urllib.parse
import xml.etree.ElementTree as ET

NS = "https://route53.amazonaws.com/doc/2013-04-01/"
KEY_ID, KEY, SESSION = "ASIAFAKEFAKEFAKEFAKE", "fake/Secret+Key0123456789abcdefghijklmno", "fake-session-token/+=="
ROLE = "openfsd-dns"


class Zone:
    def __init__(self, zid, name, private=False):
        self.id, self.name, self.private = zid, name, private
        self.records = {}  # (name, type) -> {"ttl": 30, "values": [...]} or {"alias": 1} or {"set": 1}


class Fake:
    """One of these is one instance, and the Route 53 it asks. share: another one's Route 53 with this instance."""

    def __init__(self, share=None):
        self.ipv4, self.ipv6, self.role = "203.0.113.7", None, ROLE
        self.metadata_up = True
        self.keys = {KEY_ID: (KEY, SESSION)}  # session: None for a user's own keys
        self.dns = share.dns if share else self
        if share is None:
            self.zones = [Zone("Z0PUBLIC", "example.org.")]
            self.polls = 1       # so often a change is PENDING before it is INSYNC
            self.changes = {}
            self.allowed = None  # a set of (name, type): other records are not this role's to change
        self.log = []            # (time, method, path, query, body) of requests to Route 53 with a good signature
        self.metadata_log = []
        self.wrong = []          # what a request had that it must not have
        self.fail = collections.deque()           # (regex for "METHOD path", status, body): the next answers, once each
        self.lock = threading.RLock()
        fake = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def answer(self):
                n = int(self.headers.get("Content-Length") or 0)
                body = self.rfile.read(n)
                status, out = fake.handle(self.command, self.path, self.headers, body)
                if status == 0:  # no answer at all
                    self.close_connection = True
                    return
                out = out.encode()
                self.send_response(status)
                self.send_header("Content-Length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)

            do_GET = do_PUT = do_POST = do_DELETE = answer

        class Server(http.server.ThreadingHTTPServer):
            daemon_threads = True

        self.server = Server(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()

    def handle(self, method, target, headers, body):
        path, _, query = target.partition("?")
        with self.lock:
            for f in list(self.fail):
                if re.search(f[0], f"{method} {target}"):
                    self.fail.remove(f)
                    if not path.startswith("/latest/"):
                        self.check_signature(method, path, query, headers, body)
                    return f[1], f[2]
        if path.startswith("/latest/"):
            return self.metadata(method, path, headers)
        with self.dns.lock:
            return self.route53(method, path, query, headers, body)

    # ---- the metadata service ----

    def metadata(self, method, path, headers):
        with self.lock:
            self.metadata_log.append((method, path))
        if not self.metadata_up:
            return 403, "<html>forbidden</html>"
        if headers.get("X-Forwarded-For"):
            return 403, ""
        if path == "/latest/api/token":
            ttl = headers.get("X-aws-ec2-metadata-token-ttl-seconds", "")
            if method != "PUT" or not ttl.isdigit() or not 1 <= int(ttl) <= 21600:
                return 400, ""
            return 200, "FAKE-metadata_TOKEN=="
        if headers.get("X-aws-ec2-metadata-token") != "FAKE-metadata_TOKEN==":
            return 401, ""  # as for somebody who still speaks version 1
        have = {"public-ipv4": self.ipv4, "ipv6": self.ipv6}
        if self.role:
            kid = next(iter(self.dns.keys))
            have["iam/security-credentials/"] = self.role
            have["iam/security-credentials/" + self.role] = json.dumps({
                "Code": "Success", "LastUpdated": "2026-12-31T00:00:00Z", "Type": "AWS-HMAC", "AccessKeyId": kid,
                "SecretAccessKey": self.dns.keys[kid][0], "Token": self.dns.keys[kid][1], "Expiration": "2026-12-31T06:00:00Z"}, indent=2)
        what = have.get(path[len("/latest/meta-data/"):]) if path.startswith("/latest/meta-data/") else None
        return (200, what) if what is not None else (404, "<html>404 - Not Found</html>")

    # ---- Route 53 ----

    def check_signature(self, method, path, query, headers, body):
        """None, or what is wrong. Signature Version 4, as the documentation says how to make one."""
        m = re.fullmatch(r"AWS4-HMAC-SHA256 Credential=([^/, ]+)/(\d{8})/([^/]+)/([^/]+)/aws4_request, *SignedHeaders=([a-z0-9;-]+), *"
                         r"Signature=([0-9a-f]{64})", headers.get("Authorization", ""))
        if not m:
            return self.bad("no signature")
        kid, day, region, service, signed, signature = m.groups()
        if (region, service) != ("us-east-1", "route53") or kid not in self.dns.keys:
            return self.bad(f"signed for {region}/{service} with {kid}")
        key, session = self.dns.keys[kid]
        when = headers.get("X-Amz-Date", "")
        if not re.fullmatch(day + r"T\d{6}Z", when):
            return self.bad("no date")
        if abs(time.mktime(time.strptime(when, "%Y%m%dT%H%M%SZ")) - time.mktime(time.gmtime())) > 300:
            return self.bad("signed at another time")
        if session is not None and headers.get("X-Amz-Security-Token") != session:
            return self.bad("no session token, or a wrong one")
        names = signed.split(";")
        must = {"host"} | {h.lower() for h in headers if h.lower().startswith("x-amz-")}
        if not must <= set(names) or names != sorted(names):
            return self.bad(f"not all headers are signed: {signed} but not {sorted(must - set(names))}")
        pairs = sorted(p.partition("=")[::2] for p in query.split("&")) if query else []
        canonical = "\n".join([method, path, "&".join(f"{k}={v}" for k, v in pairs),
                               *(f"{h}:{' '.join(headers[h].split())}" for h in names), "", signed, hashlib.sha256(body).hexdigest()])
        scope = f"{day}/{region}/{service}/aws4_request"
        k = b"AWS4" + key.encode()
        for part in (day, region, service, "aws4_request"):
            k = hmac.new(k, part.encode(), hashlib.sha256).digest()
        text = f"AWS4-HMAC-SHA256\n{when}\n{scope}\n{hashlib.sha256(canonical.encode()).hexdigest()}"
        if not hmac.compare_digest(hmac.new(k, text.encode(), hashlib.sha256).hexdigest(), signature):
            return self.bad("the signature is not the right one")
        return None

    def bad(self, what):
        with self.lock:
            self.wrong.append(what)
        return what

    @staticmethod
    def error(status, code, message):
        return status, (f'<?xml version="1.0"?>\n<ErrorResponse xmlns="{NS}"><Error><Type>Sender</Type><Code>{code}</Code>'
                        f"<Message>{message}</Message></Error><RequestId>b25f48e8-84fd-11e6-80d9-574e0c4664cb</RequestId></ErrorResponse>")

    def route53(self, method, path, query, headers, body):
        wrong = self.check_signature(method, path, query, headers, body)
        if wrong:
            return self.error(403, "SignatureDoesNotMatch", "The request signature we calculated does not match the signature you "
                              "provided. Check your AWS Secret Access Key and signing method. Consult the service documentation for details.")
        with self.lock:
            self.log.append((time.monotonic(), method, path, query, body.decode()))
        q = dict(urllib.parse.parse_qsl(query, keep_blank_values=True, strict_parsing=True)) if query else {}
        if method == "GET" and path == "/2013-04-01/hostedzonesbyname":
            return self.list_zones(q)
        m = re.fullmatch(r"/2013-04-01/hostedzone/([A-Z0-9]+)/rrset/?", path)
        if m:
            zone = next((z for z in self.dns.zones if z.id == m.group(1)), None)
            if zone is None:
                return self.error(404, "NoSuchHostedZone", f"No hosted zone found with ID: {m.group(1)}")
            return self.list_records(zone, q) if method == "GET" else self.change(zone, body)
        m = re.fullmatch(r"/2013-04-01/change/(C[A-Z0-9]+)", path)
        if m and method == "GET" and m.group(1) in self.dns.changes:
            c = m.group(1)
            self.dns.changes[c] -= 1
            return 200, self.change_info("GetChangeResponse", c)
        return self.error(400, "InvalidInput", f"nothing here: {method} {path}")

    @staticmethod
    def order(name):
        return [p for p in reversed(name.rstrip(".").split("."))]

    def list_zones(self, q):
        at = self.order(q["dnsname"]) if "dnsname" in q else []
        zones = sorted((z for z in self.dns.zones if self.order(z.name) >= at), key=lambda z: (self.order(z.name), z.id))
        out = "".join(
            f"<HostedZone><Id>/hostedzone/{z.id}</Id><Name>{z.name}</Name><CallerReference>Name of &lt;it&gt;</CallerReference><Config>"
            f"<Comment>its &lt;Name&gt;</Comment><PrivateZone>{str(z.private).lower()}</PrivateZone></Config>"
            f"<ResourceRecordSetCount>2</ResourceRecordSetCount></HostedZone>" for z in zones[:int(q.get("maxitems", 100))])
        return 200, (f'<?xml version="1.0"?>\n<ListHostedZonesByNameResponse xmlns="{NS}"><HostedZones>{out}</HostedZones>'
                     f"<IsTruncated>false</IsTruncated><MaxItems>100</MaxItems></ListHostedZonesByNameResponse>")

    def list_records(self, zone, q):
        at = (self.order(q["name"]), q.get("type", "")) if "name" in q else ([], "")
        found = sorted((k for k in zone.records if (self.order(k[0]), k[1]) >= at), key=lambda k: (self.order(k[0]), k[1]))
        out = ""
        for name, kind in found[:int(q.get("maxitems", 300))]:
            r = zone.records[name, kind]
            out += f"<ResourceRecordSet><Name>{name}</Name><Type>{kind}</Type>"
            if "set" in r:
                out += "<SetIdentifier>one</SetIdentifier><Weight>1</Weight>"
            if "alias" in r:
                out += ("<AliasTarget><HostedZoneId>Z2FDTNDATAQYW2</HostedZoneId><DNSName>d1.cloudfront.net.</DNSName>"
                        "<EvaluateTargetHealth>false</EvaluateTargetHealth></AliasTarget>")
            else:
                out += f"<TTL>{r['ttl']}</TTL><ResourceRecords>" + "".join(
                    f"<ResourceRecord><Value>{v}</Value></ResourceRecord>" for v in r["values"]) + "</ResourceRecords>"
            out += "</ResourceRecordSet>"
        return 200, (f'<?xml version="1.0"?>\n<ListResourceRecordSetsResponse xmlns="{NS}"><ResourceRecordSets>{out}</ResourceRecordSets>'
                     f"<IsTruncated>false</IsTruncated><MaxItems>1</MaxItems></ListResourceRecordSetsResponse>")

    def change(self, zone, body):
        def invalid(what):
            return 400, (f'<?xml version="1.0"?>\n<InvalidChangeBatch xmlns="{NS}"><Messages><Message>{what}</Message></Messages>'
                         f"<RequestId>x</RequestId></InvalidChangeBatch>")
        t = "{" + NS + "}"
        try:
            root = ET.fromstring(body)
        except ET.ParseError as e:
            return self.error(400, "MalformedXML", str(e))
        if root.tag != t + "ChangeResourceRecordSetsRequest" or [c.tag for c in root] != [t + "ChangeBatch"]:
            return self.error(400, "MalformedXML", "not a change")
        new = dict(zone.records)
        for c in root[0].find(t + "Changes"):
            if [x.tag for x in c] != [t + "Action", t + "ResourceRecordSet"] or \
               [x.tag for x in c[1]] != [t + x for x in ("Name", "Type", "TTL", "ResourceRecords")]:
                return self.error(400, "MalformedXML", "the elements are not in their order")
            action, (name, kind, ttl) = c[0].text, (x.text for x in c[1][:3])
            values = [r.find(t + "Value").text for r in c[1][3]]
            have = zone.records.get((name, kind))
            if self.dns.allowed is not None and (name, kind) not in self.dns.allowed:
                return self.error(403, "AccessDenied", "User: arn:aws:sts::123456789012:assumed-role/openfsd-dns/i-0 is not authorized to "
                                  "perform: route53:ChangeResourceRecordSets on resource: arn:aws:route53:::hostedzone/Z0PUBLIC")
            if name != zone.name and not name.endswith("." + zone.name):
                return invalid(f"[RRSet with DNS name {name} is not permitted in zone {zone.name}]")
            if (name, "CNAME") in zone.records:
                return invalid(f"[RRSet of type {kind} with DNS name {name} is not permitted because a conflicting RRSet of type CNAME "
                               f"with the same DNS name already exists in zone {zone.name}]")
            if have and "set" in have:
                return invalid(f"[RRSet with DNS name {name}, type {kind} cannot be created as other RRSets exist with the same name and type.]")
            if action == "DELETE":
                if have != {"ttl": int(ttl), "values": values}:
                    return invalid(f"[Tried to delete resource record set [name=&#39;{name}&#39;, type=&#39;{kind}&#39;] but it was not found]")
                del new[name, kind]
            elif action == "UPSERT":
                shape = {"A": r"(\d{1,3}\.){3}\d{1,3}", "AAAA": r"[0-9a-f:.]+:[0-9a-f:.]*", "SRV": r"\d+ \d+ \d+ [a-z0-9_.-]+\."}[kind]
                if not values or not all(re.fullmatch(shape, v) for v in values):
                    return invalid(f"[Invalid Resource Record: {values}]")
                new[name, kind] = {"ttl": int(ttl), "values": values}
            else:
                return self.error(400, "InvalidInput", action)
        zone.records = new
        cid = f"C{len(self.dns.changes) + 1}FAKE"
        self.dns.changes[cid] = self.dns.polls
        return 200, self.change_info("ChangeResourceRecordSetsResponse", cid)

    def change_info(self, what, cid):
        status = "PENDING" if self.dns.changes[cid] > 0 else "INSYNC"
        return (f'<?xml version="1.0"?>\n<{what} xmlns="{NS}"><ChangeInfo><Id>/change/{cid}</Id><Status>{status}</Status>'
                f"<SubmittedAt>2026-12-31T00:00:00.000Z</SubmittedAt></ChangeInfo></{what}>")
