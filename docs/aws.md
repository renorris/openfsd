# Running openfsd on AWS

A server on Amazon EC2 can get another public address at any time: the machine is replaced by a new one, or it is stopped
and started again. This page sets a server up so that the name in the join link always leads to it. Then nobody needs a
new link, and clients find the server by themselves.

| Part | What it does |
|---|---|
| a name, such as `fsd.example.org` | it is in the join link, and clients look it up again when the server does not answer |
| a hosted zone in Route 53 | Amazon's DNS service, which has the address of that name |
| `--dns route53` | the server changes that address itself, whenever its own has changed |
| an IAM role | allows the machine to do that, without a password on it |

With another DNS provider all of this works too, with [a program of your own](v2-server.md#a-program-of-your-own) in place of
`route53`. The network, the live move and most of the checks below are the same.

## What you need

- **An EC2 instance** with a public IPv4 address, an IPv6 address, or both. Linux with curl 7.86 or newer, bash 4.2 or newer, and jq:
  Amazon Linux 2023, Debian 12 and Ubuntu 24.04 are fine. Debian 11, Ubuntu 22.04, RHEL 8 and RHEL 9 have a curl that is too old.
- **A public hosted zone** in Route 53 with your domain, or a part of it, in the same AWS account.
- One of the usual regions. The program does not know the separate Route 53 of China and GovCloud.

## The network

Security group, inbound:

| Port | From | For |
|---|---|---|
| UDP 6810 | everywhere, `0.0.0.0/0` and `::/0` | clients, and the other machine in a live move |
| TCP 80 and 443 | everywhere | the website over HTTPS. Port 80 is for the certificate, and leads people to 443 |
| TCP 22 | your own address | SSH |

Outbound, allow everything, as a new security group does. The server needs DNS and HTTPS for this page.

For IPv6 the subnet and the instance need IPv6 addresses. If the machine has both kinds, both go into the DNS.

## What the server may do

Create a policy in IAM with this text, and put in your zone's ID (Route 53 shows it beside the zone) and your name, in small
letters:

```json
{
  "Version": "2012-10-17",
  "Statement": [
    {
      "Effect": "Allow",
      "Action": "route53:ChangeResourceRecordSets",
      "Resource": "arn:aws:route53:::hostedzone/Z0123456789ABCDEFGHIJ",
      "Condition": {
        "ForAllValues:StringEquals": {
          "route53:ChangeResourceRecordSetsNormalizedRecordNames": [
            "fsd.example.org",
            "_openfsd._udp.fsd.example.org"
          ],
          "route53:ChangeResourceRecordSetsRecordTypes": ["A", "AAAA", "SRV"],
          "route53:ChangeResourceRecordSetsActions": ["UPSERT", "DELETE"]
        }
      }
    },
    {
      "Effect": "Allow",
      "Action": "route53:ListResourceRecordSets",
      "Resource": "arn:aws:route53:::hostedzone/Z0123456789ABCDEFGHIJ"
    },
    {
      "Effect": "Allow",
      "Action": "route53:GetChange",
      "Resource": "arn:aws:route53:::change/*"
    }
  ]
}
```

Whoever gets into the machine can then change this one name, and nothing else of your domain.

Create a role for EC2 with this policy, and attach it to the instance as its IAM role. The server gets its credentials from the
machine's metadata service, and they change by themselves. No key has to be stored anywhere.

Give the server the zone's ID too (`OPENFSD_ROUTE53_ZONE`, below). Without it, it looks for the zone by the name, and then the policy
also has to allow `route53:ListHostedZonesByName` on `"Resource": "*"`.

**The metadata service** needs no change when openfsd runs directly on the instance. The server uses version 2 of it (IMDSv2),
so you can require that version. [In a container](#in-a-container) it needs one more hop.

## Set it up

Install openfsd ([install guide](install.md)) with the name:

```sh
curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh |
    sudo bash -s -- --host fsd.example.org
```

For HTTPS on the website, the name has to lead to the machine before the certificate can be made. So turn on `--dns` first,
and then set up HTTPS with `sudo openfsdctl setup`:

```sh
sudo openfsdctl set OPENFSD_DNS=route53 OPENFSD_ROUTE53_ZONE=Z0123456789ABCDEFGHIJ
```

The log says when it is done:

```
$ sudo journalctl -u openfsd | grep dns:
dns: /usr/local/share/openfsd/dns-route53 makes fsd.example.org lead to this server
dns: fsd.example.org leads to 203.0.113.7 now, port 6810
```

From now on these records are the server's. Do not change them by hand, and do not use them for anything else:

- A and AAAA of the name. It removes the one for which the machine has no address.
- SRV of `_openfsd._udp.` and the name. It is there only while the server has another port than 6810, for
  [join links without a port](v2-server.md#a-join-link-without-a-port).

If the website has a name of its own, make that a CNAME of this one, and it follows too. When you turn `--dns` off, the records
stay as they are.

**How long others remember the address** is `--dns-ttl`, 30 seconds. A new address is found after about that time. A shorter one
gains little, because clients wait up to 30 seconds between two attempts.

## Replacing a machine

A new machine can [take over](handoff.md) while people are online, and they do not notice. It gets the database and everybody who is online, and then
changes the DNS. Both machines run for a while, and each has its own address.

**Once, on the old machine,** allow it. This restarts the server, so do it long before:

```sh
sudo openfsdctl set OPENFSD_HANDOFF=on
```

**Then, on the day:**

1. Start a new instance with the same security group and the same IAM role.
2. Install openfsd on it without starting it, the same version as on the old one or a newer one:

    ```sh
    curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh |
        sudo bash -s -- --yes --no-start
    ```

3. Bring the server's key over, from your own computer. It is as secret as the database, so let it touch no other disk:

    ```sh
    ssh OLD sudo cat /var/lib/openfsd/openfsd-v2.key |
        ssh NEW 'sudo install -o openfsd -g openfsd -m 0600 /dev/stdin /var/lib/openfsd/openfsd-v2.key'
    ```

4. On the new machine, enter the settings. `198.51.100.4` is the old machine's address. Do not use the name here, because
   it will soon lead to the new one:

    ```sh
    sudo openfsdctl set --no-restart OPENFSD_V2_PUBLIC_HOST=fsd.example.org \
        OPENFSD_DNS=route53 OPENFSD_ROUTE53_ZONE=Z0123456789ABCDEFGHIJ OPENFSD_HANDOFF=on \
        OPENFSD_TAKE_OVER=198.51.100.4:6810 OPENFSD_TAKE_OVER_AS=auto
    ```

    `auto` means that the server asks the metadata service for its public address. openfsdctl warns that it sets
    `OPENFSD_TAKE_OVER` itself: that is about networks of several servers, and does not matter here. Settings that you have changed on the
    old machine are in its `/etc/openfsd/openfsd.env`: enter them here as well.

5. Start it, and watch:

    ```sh
    sudo systemctl enable --now openfsd
    sudo journalctl -u openfsd -f
    ```

    `handoff: this is the server now` says that it has taken over, and `dns: fsd.example.org leads to … now` that the name leads
    to it.
6. If the website has HTTPS, run `sudo openfsdctl setup` on the new machine to set that up again. The website is away until
   then.
7. **Leave the old machine running for ten minutes more.** It sends everybody on who still comes to the old address. Then look
   whether people are online on the new one, and terminate the old one. Its database is an old copy now.

If something goes wrong before `this is the server now`, the old machine is still the server, and nothing is lost.
[When something goes wrong](handoff.md#when-something-goes-wrong) has the details. The old machine never changes the DNS again
once it has handed over, not even when it is started again.

## Stopping and starting a machine

When an instance is stopped and started, it gets another public IPv4 address, unless it has an Elastic IP. The server
starts with the machine, asks for the address, and changes the DNS. There is nothing to do.

**People online do not notice** if it takes less than two minutes: the server tells their programs before it stops, and they go on by themselves, at the
new address ([restarts](v2-server.md#restarts)). Stopping and starting an instance can take longer than that. For more time, before you stop it:

```sh
sudo openfsdctl set OPENFSD_RESTART_QUIET=300
```

After that time programs say that the connection is lost, and go on trying. For three minutes more they still get the same session back. Later
they log in again with the stored password. If you can, [replace the machine](#replacing-a-machine) instead: then nobody is without a
server, however long it takes.

The database is on the instance's disk. An EBS volume keeps it, but the instance store of some machine types is
empty after a stop.

If you change the address of a running machine, the server notices when its clients fall silent. With nobody online it
does not notice: restart it then, with `sudo systemctl restart openfsd`.

## An Elastic IP instead

An Elastic IP is a public IPv4 address that stays yours. The machine keeps it when it is stopped, and you can give it to
another machine. Let the name lead to it once, by hand, and you need no `--dns`.

This is the simpler way if one machine does the job and is seldom replaced. You can also replace the machine without a live move: stop the server, attach
the volume with its database and the Elastic IP to the new machine, and start the server there. If that takes less than two minutes, nobody notices.

For a live move it is not enough: both machines run
at the same time and need an address each, and an Elastic IP is only at one of them. Do not take the Elastic IP away from a server that is running:
that cannot be announced, and people see that the connection is lost.

An Elastic IP and `--dns route53` can also be used together. The server then puts the Elastic IP into the DNS.

## In a container

The image of openfsd has curl, but not bash, jq and the program itself. Without them `--dns route53` cannot work there. Add them in an
image of your own, with `deploy/dns/route53` from the source:

```dockerfile
FROM ghcr.io/renorris/openfsd:2
USER root
RUN apk add --no-cache bash jq
COPY --chmod=0755 route53 /usr/local/share/openfsd/dns-route53
USER 10001:10001
```

A container is one network hop further away from the metadata service, which answers only one hop far at first. Allow two:

```sh
aws ec2 modify-instance-metadata-options --instance-id i-0123456789abcdef0 \
    --http-tokens required --http-put-response-hop-limit 2
```

Then every container on that machine can get the role's credentials, so run no others there that you do not trust.

## When it does not work

The server's log has the reason, in a line that begins with `dns: could not make sure that`. It goes on trying, so once the
reason is gone, the next attempt works: at the latest after 5 minutes, or at once after a restart.

| What the line says | What to do |
|---|---|
| `the instance's metadata service did not answer` | In a container, allow two hops (above). Otherwise see whether the metadata service is turned on for the instance |
| `this instance has no public IPv4 address and no IPv6 address` | The instance was started without a public address. Give it an Elastic IP, or start another one in a subnet that hands out addresses |
| `the program found no public address that this server listens on` | `OPENFSD_V2_LISTEN` is for one kind of address, and the machine has only the other |
| `this instance has no IAM role` | Attach the role to the instance |
| `… HTTP status 403, AccessDenied: …` | The policy does not allow it. Compare the zone's ID and the name with those of the server. The name in the policy is in small letters and without a dot at its end |
| `… InvalidClientTokenId …` or `… SignatureDoesNotMatch …` | `AWS_ACCESS_KEY_ID` and `AWS_SECRET_ACCESS_KEY` are set for the server, and wrong. Take them out, and the role counts |
| `Route 53 has no public hosted zone for …` | The zone is private, or in another AWS account |
| `there are several public hosted zones …` | Set `OPENFSD_ROUTE53_ZONE` to the ID of the one that your domain uses |
| `… has a … record that leads elsewhere` | The name has an alias or a record with a routing policy. Delete it in Route 53 |
| `curl … is too old`, `the program … is missing` | See [what you need](#what-you-need) |
| `Route 53 could not be asked: …` | The security group or the network lets no HTTPS out, or Route 53 has a fault |

You can run the program yourself. It says the same, at once:

```sh
sudo /usr/local/share/openfsd/dns-route53 addresses
sudo OPENFSD_ROUTE53_ZONE=Z0123456789ABCDEFGHIJ \
    /usr/local/share/openfsd/dns-route53 point fsd.example.org 6810 30 203.0.113.7
```

If the log is fine and clients still do not come:

- **What does the DNS say?** `dig +short fsd.example.org` should show the machine's address. If it shows another one, perhaps the
  domain does not use this hosted zone: the name servers at your registrar have to be those of the zone.
- **Does another server have the same name?** Then the two take it from each other. Each needs a name of its own.
- **Is UDP 6810 open?** Look at the security group, and at the firewall on the machine: `sudo openfsdctl firewall`.
- **What is in the join link?** A link with an IP address in it leads only there. Links with the name follow.
- **Some take longer than others.** Some providers' DNS servers remember an address for longer than they should.
